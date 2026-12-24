/* Certificates. See include/kernel/x509.h.
 *
 * The roots are Mozilla's list, as /etc/ssl/certs.pem in the initrd, read
 * the first time a chain is checked. A certificate is parsed only as far as
 * checking needs: what is signed and its signature, issuer and subject (as
 * their DER bytes, which is how chains are matched), the dates, the key,
 * the names (subjectAltName) and whether it may sign others
 * (basicConstraints). */

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/pubkey.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/x509.h>

#ifndef X509_HOST_TEST
#include <kernel/vfs.h>
#endif

#define ROOTS_FILE "/etc/ssl/certs.pem"
#define CHAIN_MAX  8
#define ROOTS_MAX  256

typedef struct {
    const uint8_t *p;
    size_t         n;
} der_t;

#define KEY_RSA 1
#define KEY_EC  2

typedef struct {
    der_t    whole, tbs, sig_alg, sig;
    der_t    issuer, subject, spki;
    uint64_t not_before, not_after;
    int      key;
    der_t    rsa_n, rsa_e;
    int      curve;
    der_t    point;
    der_t    san;
    int      ca;
} cert_t;

static char why_text[128] = "not checked";

static int fail(const char *what)
{
    ksnprintf(why_text, sizeof(why_text), "%s", what);
    return -1;
}

const char *x509_why(void)
{
    return why_text;
}

/* -- DER ---------------------------------------------------------------------------------------- */

/* The next TLV: its tag, and value; the whole of it into *all if asked. */
static int next(der_t *in, int want, der_t *val, der_t *all)
{
    if (in->n < 2) {
        return 0;
    }
    const uint8_t *start = in->p;
    const uint8_t  tag   = in->p[0];
    size_t         len   = in->p[1], hl = 2;
    if (len & 0x80) {
        const size_t k = len & 0x7F;
        if (k == 0 || k > 3 || in->n < 2 + k) {
            return 0;
        }
        len = 0;
        for (size_t i = 0; i < k; i++) {
            len = len << 8 | in->p[2 + i];
        }
        hl += k;
    }
    if (len > in->n - hl || (want >= 0 && tag != want)) {
        return 0;
    }
    if (val != NULL) {
        val->p = in->p + hl;
        val->n = len;
    }
    if (all != NULL) {
        all->p = start;
        all->n = hl + len;
    }
    in->p += hl + len;
    in->n -= hl + len;
    return tag;
}

static int oid_is(der_t oid, const uint8_t *want, size_t n)
{
    return oid.n == n && memcmp(oid.p, want, n) == 0;
}

static const uint8_t OID_RSA[]      = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 };
static const uint8_t OID_EC[]       = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01 };
static const uint8_t OID_P256[]     = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 };
static const uint8_t OID_P384[]     = { 0x2b, 0x81, 0x04, 0x00, 0x22 };
static const uint8_t OID_RSA256[]   = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b };
static const uint8_t OID_RSA384[]   = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0c };
static const uint8_t OID_RSA512[]   = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0d };
static const uint8_t OID_ECDSA256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02 };
static const uint8_t OID_ECDSA384[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x03 };
static const uint8_t OID_ECDSA512[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x04 };
static const uint8_t OID_SAN[]      = { 0x55, 0x1d, 0x11 };
static const uint8_t OID_BC[]       = { 0x55, 0x1d, 0x13 };

#define OIDEQ(o, w) oid_is(o, w, sizeof(w))

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned mp  = m > 2 ? m - 3 : m + 9;
    const unsigned doy = (153 * mp + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int digits(const uint8_t *p, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') {
            return -1;
        }
        v = v * 10 + (p[i] - '0');
    }
    return v;
}

static int read_time(der_t *in, uint64_t *out)
{
    der_t     v;
    const int tag = next(in, -1, &v, NULL);
    int       y;
    const uint8_t *p = v.p;
    if (tag == 0x17 && v.n >= 13) {
        y = digits(p, 2);
        y += y < 50 ? 2000 : 1900;
        p += 2;
    } else if (tag == 0x18 && v.n >= 15) {
        y = digits(p, 4);
        p += 4;
    } else {
        return 0;
    }
    const int mo = digits(p, 2), d = digits(p + 2, 2), h = digits(p + 4, 2), mi = digits(p + 6, 2), s = digits(p + 8, 2);
    if (y < 0 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || mi < 0 || s < 0) {
        return 0;
    }
    *out = (uint64_t)(days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + h * 3600 + mi * 60 + s);
    return 1;
}

static int parse(const uint8_t *der, size_t n, cert_t *c)
{
    memset(c, 0, sizeof(*c));
    der_t in = { der, n }, cert, tbs, v, alg;
    if (!next(&in, 0x30, &cert, &c->whole) || !next(&cert, 0x30, &tbs, &c->tbs) || !next(&cert, 0x30, &alg, NULL) ||
        !next(&alg, 0x06, &c->sig_alg, NULL) || !next(&cert, 0x03, &c->sig, NULL) || c->sig.n < 1) {
        return 0;
    }
    c->sig.p++, c->sig.n--; /* the unused-bits byte */
    if (tbs.n > 0 && tbs.p[0] == 0xA0 && !next(&tbs, 0xA0, NULL, NULL)) {
        return 0;
    }
    der_t validity, spki, spki_alg, key_oid, key_bits;
    if (!next(&tbs, 0x02, NULL, NULL) || !next(&tbs, 0x30, NULL, NULL) || !next(&tbs, 0x30, NULL, &c->issuer) ||
        !next(&tbs, 0x30, &validity, NULL) || !read_time(&validity, &c->not_before) ||
        !read_time(&validity, &c->not_after) || !next(&tbs, 0x30, NULL, &c->subject) ||
        !next(&tbs, 0x30, &spki, &c->spki) || !next(&spki, 0x30, &spki_alg, NULL) ||
        !next(&spki_alg, 0x06, &key_oid, NULL) || !next(&spki, 0x03, &key_bits, NULL) || key_bits.n < 1) {
        return 0;
    }
    key_bits.p++, key_bits.n--;
    if (OIDEQ(key_oid, OID_RSA)) {
        der_t seq;
        if (!next(&key_bits, 0x30, &seq, NULL) || !next(&seq, 0x02, &c->rsa_n, NULL) || !next(&seq, 0x02, &c->rsa_e, NULL)) {
            return 0;
        }
        c->key = KEY_RSA;
    } else if (OIDEQ(key_oid, OID_EC)) {
        der_t curve;
        if (!next(&spki_alg, 0x06, &curve, NULL)) {
            return 0;
        }
        c->curve = OIDEQ(curve, OID_P256) ? CURVE_P256 : OIDEQ(curve, OID_P384) ? CURVE_P384 : 0;
        c->point = key_bits;
        c->key   = c->curve != 0 ? KEY_EC : 0;
    }
    /* Extensions, in [3]. */
    while (tbs.n > 0) {
        const uint8_t tag = tbs.p[0];
        if (!next(&tbs, -1, &v, NULL)) {
            break;
        }
        if (tag != 0xA3) {
            continue;
        }
        der_t exts;
        if (!next(&v, 0x30, &exts, NULL)) {
            break;
        }
        der_t ext;
        while (next(&exts, 0x30, &ext, NULL)) {
            der_t oid, val;
            if (!next(&ext, 0x06, &oid, NULL)) {
                continue;
            }
            if (ext.n > 0 && ext.p[0] == 0x01) {
                next(&ext, 0x01, NULL, NULL); /* critical */
            }
            if (!next(&ext, 0x04, &val, NULL)) {
                continue;
            }
            if (OIDEQ(oid, OID_SAN)) {
                next(&val, 0x30, &c->san, NULL);
            } else if (OIDEQ(oid, OID_BC)) {
                der_t bc, b;
                if (next(&val, 0x30, &bc, NULL) && bc.n > 0 && bc.p[0] == 0x01 && next(&bc, 0x01, &b, NULL) && b.n == 1) {
                    c->ca = b.p[0] != 0;
                }
            }
        }
    }
    return 1;
}

/* -- signatures ------------------------------------------------------------------------------------ */

/* Does key's cert sign this signature over these bytes, with this algorithm? */
static int check_sig(const cert_t *key, const der_t *alg, const uint8_t *data, size_t n, const der_t *sig)
{
    uint8_t digest[64];
    int     hash = 0, ecdsa = 0;
    if (OIDEQ(*alg, OID_RSA256) || OIDEQ(*alg, OID_ECDSA256)) {
        hash = HASH_SHA256;
    } else if (OIDEQ(*alg, OID_RSA384) || OIDEQ(*alg, OID_ECDSA384)) {
        hash = HASH_SHA384;
    } else if (OIDEQ(*alg, OID_RSA512) || OIDEQ(*alg, OID_ECDSA512)) {
        hash = HASH_SHA512;
    } else {
        return fail("a certificate is signed with an algorithm this does not check");
    }
    ecdsa             = OIDEQ(*alg, OID_ECDSA256) || OIDEQ(*alg, OID_ECDSA384) || OIDEQ(*alg, OID_ECDSA512);
    const size_t dlen = hash_of(hash, data, n, digest);
    if (ecdsa) {
        der_t s = *sig, seq, r, ss;
        if (key->key != KEY_EC || !next(&s, 0x30, &seq, NULL) || !next(&seq, 0x02, &r, NULL) || !next(&seq, 0x02, &ss, NULL)) {
            return 0;
        }
        return ecdsa_verify(key->curve, key->point.p, key->point.n, digest, dlen, r.p, r.n, ss.p, ss.n);
    }
    return key->key == KEY_RSA &&
           rsa_verify_pkcs1(key->rsa_n.p, key->rsa_n.n, key->rsa_e.p, key->rsa_e.n, hash, digest, sig->p, sig->n);
}

/* -- names ---------------------------------------------------------------------------------------- */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int name_matches(const uint8_t *pat, size_t n, const char *host)
{
    const size_t hl = strlen(host);
    if (n >= 2 && pat[0] == '*' && pat[1] == '.') {
        /* One label, not more, not none. */
        const char *dot = strchr(host, '.');
        if (dot == NULL || dot == host) {
            return 0;
        }
        host = dot;
        pat++, n--;
        if (strlen(host) != n) {
            return 0;
        }
    } else if (hl != n) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (lower((char)pat[i]) != lower(host[i])) {
            return 0;
        }
    }
    return 1;
}

static int names_host(const cert_t *c, const char *host)
{
    der_t names = c->san, v;
    int   tag;
    while ((tag = next(&names, -1, &v, NULL)) != 0) {
        if (tag == 0x82 && name_matches(v.p, v.n, host)) {
            return 1;
        }
    }
    return 0;
}

/* -- the roots --------------------------------------------------------------------------------------- */

static cert_t  *roots;
static int      nroots = -1;
static uint8_t *roots_der;

static int b64(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
           : c == '+'           ? 62
           : c == '/'           ? 63
                                : -1;
}

/* Every certificate in a PEM file: decoded into one buffer, parsed. */
int x509_load_roots(const char *pem, size_t len)
{
    roots_der = kmalloc(len);
    roots     = kmalloc(sizeof(cert_t) * ROOTS_MAX);
    if (roots_der == NULL || roots == NULL) {
        return 0;
    }
    size_t at = 0;
    int    n  = 0;
    for (const char *p = pem; p < pem + len && n < ROOTS_MAX;) {
        const char *begin = strstr(p, "-----BEGIN CERTIFICATE-----");
        if (begin == NULL) {
            break;
        }
        const char *end = strstr(begin, "-----END CERTIFICATE-----");
        if (end == NULL) {
            break;
        }
        const size_t start = at;
        uint32_t     acc   = 0;
        int          bits  = 0;
        for (const char *c = begin + 27; c < end; c++) {
            const int v = b64(*c);
            if (v < 0) {
                continue;
            }
            acc = acc << 6 | (uint32_t)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                roots_der[at++] = (uint8_t)(acc >> bits);
            }
        }
        if (parse(roots_der + start, at - start, &roots[n])) {
            n++;
        }
        p = end + 25;
    }
    nroots = n;
    return n;
}

static int load_roots(void)
{
    if (nroots >= 0) {
        return nroots;
    }
#ifndef X509_HOST_TEST
    char    *pem;
    uint64_t len;
    if (vfs_read_file(ROOTS_FILE, NULL, &pem, &len) != VFS_OK) {
        nroots = 0;
        return 0;
    }
    x509_load_roots(pem, len);
    kfree(pem);
#else
    nroots = 0;
#endif
    return nroots;
}

static int same(const der_t *a, const der_t *b)
{
    return a->n == b->n && memcmp(a->p, b->p, a->n) == 0;
}

/* -- a server's chain ----------------------------------------------------------------------------------- */

int x509_check_chain(const cert_t *chain, int n, const char *host, uint64_t now);

int x509_check_signed(const uint8_t *list, size_t len, int tls12, const char *host, const uint8_t alg[2],
                      const uint8_t *sig, size_t siglen, const uint8_t *content, size_t clen)
{
    if (load_roots() <= 0) {
        return fail("no root certificates to check against (" ROOTS_FILE ")");
    }
    /* TLS 1.3's: certificate_request_context, then the list, each a
     * certificate and its extensions. TLS 1.2's: the list, certificates alone. */
    der_t in = { list, len };
    if (in.n < 4) {
        return fail("an empty certificate list");
    }
    if (!tls12) {
        const size_t ctx = in.p[0];
        in.p += 1 + ctx, in.n -= 1 + ctx;
    }
    if (in.n < 3) {
        return fail("an empty certificate list");
    }
    size_t total = (size_t)in.p[0] << 16 | (size_t)in.p[1] << 8 | in.p[2];
    in.p += 3, in.n -= 3;
    total = total < in.n ? total : in.n;
    cert_t local[CHAIN_MAX]; /* on the stack: two tasks may be checking at once */
    int    nc = 0;
    for (size_t at = 0; at + 3 <= total && nc < CHAIN_MAX;) {
        const size_t cl = (size_t)in.p[at] << 16 | (size_t)in.p[at + 1] << 8 | in.p[at + 2];
        if (at + 3 + cl + (tls12 ? 0 : 2) > total) {
            break;
        }
        if (!parse(in.p + at + 3, cl, &local[nc])) {
            return fail("a certificate that does not parse");
        }
        nc++;
        if (tls12) {
            at += 3 + cl;
        } else {
            const size_t el = (size_t)in.p[at + 3 + cl] << 8 | in.p[at + 3 + cl + 1];
            at += 3 + cl + 2 + el;
        }
    }
    if (nc == 0) {
        return fail("no certificate");
    }
    if (x509_check_chain(local, nc, host, timer_unix_time()) != 0) {
        return -1;
    }

    /* What the server signed - the handshake, or TLS 1.2's key exchange - with the first certificate's key. */
    const cert_t  *leaf = &local[0];
    const uint16_t a    = (uint16_t)(alg[0] << 8 | alg[1]);
    uint8_t        digest[64];
    int            ok = 0;
    if (tls12 && (a == 0x0401 || a == 0x0501 || a == 0x0601)) {
        /* PKCS#1 v1.5: TLS 1.2 has it for this, TLS 1.3 only in certificates. */
        const int hash = a == 0x0401 ? HASH_SHA256 : a == 0x0501 ? HASH_SHA384 : HASH_SHA512;
        hash_of(hash, content, clen, digest);
        ok = leaf->key == KEY_RSA &&
             rsa_verify_pkcs1(leaf->rsa_n.p, leaf->rsa_n.n, leaf->rsa_e.p, leaf->rsa_e.n, hash, digest, sig, siglen);
    } else if (a == 0x0403 || a == 0x0503 || a == 0x0603) {
        const int hash = a == 0x0403 ? HASH_SHA256 : a == 0x0503 ? HASH_SHA384 : HASH_SHA512;
        const size_t dl = hash_of(hash, content, clen, digest);
        der_t s = { sig, siglen }, seq, r, ss;
        ok = leaf->key == KEY_EC && next(&s, 0x30, &seq, NULL) && next(&seq, 0x02, &r, NULL) && next(&seq, 0x02, &ss, NULL) &&
             ecdsa_verify(leaf->curve, leaf->point.p, leaf->point.n, digest, dl, r.p, r.n, ss.p, ss.n);
    } else if (a == 0x0804 || a == 0x0805 || a == 0x0806) {
        const int hash = a == 0x0804 ? HASH_SHA256 : a == 0x0805 ? HASH_SHA384 : HASH_SHA512;
        hash_of(hash, content, clen, digest);
        ok = leaf->key == KEY_RSA &&
             rsa_verify_pss(leaf->rsa_n.p, leaf->rsa_n.n, leaf->rsa_e.p, leaf->rsa_e.n, hash, digest, sig, siglen);
    } else {
        return fail("the server signed the handshake with an algorithm this does not check");
    }
    if (!ok) {
        return fail("the server's signature over the handshake does not check out");
    }
    ksnprintf(why_text, sizeof(why_text), "verified");
    return 0;
}

int x509_check_server(const uint8_t *list, size_t len, const char *host, const uint8_t alg[2], const uint8_t *sig,
                      size_t siglen, const uint8_t th[32])
{
    /* TLS 1.3's CertificateVerify signs 64 spaces, a context string, a zero, the transcript's hash. */
    uint8_t content[64 + 34 + 32];
    memset(content, 0x20, 64);
    memcpy(content + 64, "TLS 1.3, server CertificateVerify", 33);
    content[97] = 0;
    memcpy(content + 98, th, 32);
    return x509_check_signed(list, len, 0, host, alg, sig, siglen, content, sizeof(content));
}

/* The chain, from the server's certificate to one of the roots. */
int x509_check_chain(const cert_t *chain, int n, const char *host, uint64_t now)
{
    if (host != NULL && !names_host(&chain[0], host)) {
        ksnprintf(why_text, sizeof(why_text), "the certificate is not for %s", host);
        return -1;
    }
    const cert_t *cur = &chain[0];
    for (int depth = 0; depth < CHAIN_MAX + 1; depth++) {
        if (now != 0 && (now < cur->not_before || now > cur->not_after)) {
            return fail(now > cur->not_after ? "a certificate in the chain has expired"
                                             : "a certificate in the chain is not valid yet");
        }
        /* A root itself, or signed by one. */
        for (int i = 0; i < nroots; i++) {
            if (same(&roots[i].subject, &cur->subject) && same(&roots[i].spki, &cur->spki)) {
                return 0;
            }
        }
        for (int i = 0; i < nroots; i++) {
            if (same(&roots[i].subject, &cur->issuer) &&
                check_sig(&roots[i], &cur->sig_alg, cur->tbs.p, cur->tbs.n, &cur->sig) == 1) {
                return 0;
            }
        }
        /* Else the next one up, from what the server sent. */
        const cert_t *up = NULL;
        for (int i = 0; i < n && up == NULL; i++) {
            up = &chain[i] != cur && same(&chain[i].subject, &cur->issuer) ? &chain[i] : NULL;
        }
        if (up == NULL) {
            return fail("the chain does not lead to a root this trusts");
        }
        const int s = check_sig(up, &cur->sig_alg, cur->tbs.p, cur->tbs.n, &cur->sig);
        if (s != 1) {
            return s < 0 ? -1 : fail("a signature in the chain does not check out");
        }
        if (!up->ca) {
            return fail("a certificate in the chain may not sign others");
        }
        cur = up;
    }
    return fail("the chain is too long");
}

#ifdef X509_HOST_TEST
/* For the host test: each root's own signature, checked. */
int x509_test_roots(int *checked, int *unsupported)
{
    int bad = 0;
    *checked = *unsupported = 0;
    for (int i = 0; i < nroots; i++) {
        const int r = check_sig(&roots[i], &roots[i].sig_alg, roots[i].tbs.p, roots[i].tbs.n, &roots[i].sig);
        if (r < 0) {
            (*unsupported)++;
        } else if (r == 1) {
            (*checked)++;
        } else {
            bad++;
        }
    }
    return bad;
}
#endif
