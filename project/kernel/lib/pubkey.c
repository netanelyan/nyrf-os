/* Public-key signatures, verified. See include/kernel/pubkey.h. */

#include <kernel/crypto.h>
#include <kernel/pubkey.h>
#include <kernel/string.h>

#define NW 132 /* words: 4096 bits, and room to carry */

size_t hash_of(int hash, const void *data, size_t len, uint8_t *out)
{
    if (hash == HASH_SHA256) {
        sha256(data, len, out);
        return 32;
    }
    sha512_t s;
    if (hash == HASH_SHA384) {
        sha384_init(&s);
    } else {
        sha512_init(&s);
    }
    sha512_update(&s, data, len);
    sha512_final(&s, out);
    return hash == HASH_SHA384 ? 48 : 64;
}

/* -- numbers: little-endian 32-bit words ---------------------------------------------------- */

static void from_bytes(uint32_t *x, int len, const uint8_t *b, size_t n)
{
    memset(x, 0, (size_t)len * 4);
    for (size_t i = 0; i < n && i < (size_t)len * 4; i++) {
        x[i / 4] |= (uint32_t)b[n - 1 - i] << (8 * (i % 4));
    }
}

static void to_bytes(const uint32_t *x, int len, uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        b[n - 1 - i] = i < (size_t)len * 4 ? (uint8_t)(x[i / 4] >> (8 * (i % 4))) : 0;
    }
}

static int cmp(const uint32_t *a, const uint32_t *b, int len)
{
    for (int i = len - 1; i >= 0; i--) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

static int is_zero(const uint32_t *a, int len)
{
    uint32_t v = 0;
    for (int i = 0; i < len; i++) {
        v |= a[i];
    }
    return v == 0;
}

static uint32_t add_to(uint32_t *r, const uint32_t *a, const uint32_t *b, int len)
{
    uint64_t c = 0;
    for (int i = 0; i < len; i++) {
        c += (uint64_t)a[i] + b[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
    return (uint32_t)c;
}

static uint32_t sub_from(uint32_t *r, const uint32_t *a, const uint32_t *b, int len)
{
    int64_t c = 0;
    for (int i = 0; i < len; i++) {
        c += (int64_t)a[i] - b[i];
        r[i] = (uint32_t)c;
        c >>= 32; /* -1 on a borrow: arithmetic shift */
    }
    return c != 0;
}

static int bits_of(const uint32_t *a, int len)
{
    for (int i = len - 1; i >= 0; i--) {
        if (a[i] != 0) {
            return i * 32 + 32 - __builtin_clz(a[i]);
        }
    }
    return 0;
}

/* -- Montgomery arithmetic ------------------------------------------------------------------ */

typedef struct {
    int      len;
    uint32_t m[NW], r2[NW], one[NW]; /* the modulus; R^2 and R mod it, R = 2^(32 len) */
    uint32_t minv;                   /* -m^-1 mod 2^32 */
} mont_t;

static void mont_mul(const mont_t *c, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    uint32_t  t[NW + 2];
    const int n = c->len;
    memset(t, 0, (size_t)(n + 2) * 4);
    for (int i = 0; i < n; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < n; j++) {
            carry += (uint64_t)t[j] + (uint64_t)a[j] * b[i];
            t[j] = (uint32_t)carry;
            carry >>= 32;
        }
        carry += t[n];
        t[n]     = (uint32_t)carry;
        t[n + 1] = (uint32_t)(carry >> 32);
        const uint32_t q = t[0] * c->minv;
        carry            = ((uint64_t)t[0] + (uint64_t)q * c->m[0]) >> 32;
        for (int j = 1; j < n; j++) {
            carry += (uint64_t)t[j] + (uint64_t)q * c->m[j];
            t[j - 1] = (uint32_t)carry;
            carry >>= 32;
        }
        carry += t[n];
        t[n - 1] = (uint32_t)carry;
        t[n]     = t[n + 1] + (uint32_t)(carry >> 32);
    }
    if (t[n] != 0 || cmp(t, c->m, n) >= 0) {
        sub_from(t, t, c->m, n);
    }
    memcpy(r, t, (size_t)n * 4);
}

static int mont_init(mont_t *c, const uint32_t *m, int len)
{
    if (len <= 0 || len > NW - 1 || (m[0] & 1) == 0) {
        return 0; /* Montgomery needs an odd modulus */
    }
    c->len = len;
    memcpy(c->m, m, (size_t)len * 4);
    uint32_t x = m[0]; /* m^-1 mod 2^32, by Newton's iteration */
    for (int i = 0; i < 5; i++) {
        x *= 2 - m[0] * x;
    }
    c->minv = 0 - x;
    /* R^2 mod m: 1, doubled 64 len times, reduced as it goes. */
    uint32_t t[NW + 1];
    memset(t, 0, sizeof(t));
    t[0] = 1;
    for (int i = 0; i < 64 * len; i++) {
        uint32_t top = 0;
        for (int j = 0; j < len; j++) {
            const uint32_t next = t[j] >> 31;
            t[j]                = t[j] << 1 | top;
            top                 = next;
        }
        if (top || cmp(t, m, len) >= 0) {
            sub_from(t, t, m, len);
        }
    }
    memcpy(c->r2, t, (size_t)len * 4);
    uint32_t one[NW] = { 1 };
    mont_mul(c, c->one, one, c->r2);
    return 1;
}

static void to_mont(const mont_t *c, uint32_t *r, const uint32_t *a)
{
    mont_mul(c, r, a, c->r2);
}

static void from_mont(const mont_t *c, uint32_t *r, const uint32_t *a)
{
    uint32_t one[NW] = { 1 };
    mont_mul(c, r, a, one);
}

/* base^exp, both in and out in Montgomery form; exp an ordinary number. */
static void mont_pow(const mont_t *c, uint32_t *r, const uint32_t *base, const uint32_t *exp, int elen)
{
    uint32_t x[NW];
    memcpy(x, c->one, (size_t)c->len * 4);
    for (int i = bits_of(exp, elen) - 1; i >= 0; i--) {
        mont_mul(c, x, x, x);
        if ((exp[i / 32] >> (i % 32)) & 1) {
            mont_mul(c, x, x, base);
        }
    }
    memcpy(r, x, (size_t)c->len * 4);
}

static void mod_add(const mont_t *c, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    if (add_to(r, a, b, c->len) || cmp(r, c->m, c->len) >= 0) {
        sub_from(r, r, c->m, c->len);
    }
}

static void mod_sub(const mont_t *c, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    if (sub_from(r, a, b, c->len)) {
        add_to(r, r, c->m, c->len);
    }
}

/* -- RSA --------------------------------------------------------------------------------------- */

/* sig^e mod n, as k bytes: 1, or 0 if the numbers do not make sense. */
static int rsa_public(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, const uint8_t *sig, size_t slen,
                      uint8_t *em, size_t *k)
{
    while (nlen > 0 && n[0] == 0) {
        n++, nlen--;
    }
    while (elen > 0 && e[0] == 0) {
        e++, elen--;
    }
    if (nlen == 0 || nlen > 512 || elen == 0 || elen > 8 || slen > nlen + 1) {
        return 0;
    }
    mont_t   c; /* not static: two tasks may verify at once */
    uint32_t      m[NW], s[NW], x[NW], ex[4];
    const int     len = (int)((nlen + 3) / 4);
    from_bytes(m, len, n, nlen);
    from_bytes(s, len, sig, slen);
    from_bytes(ex, 2, e, elen);
    if (cmp(s, m, len) >= 0 || !mont_init(&c, m, len)) {
        return 0;
    }
    to_mont(&c, x, s);
    mont_pow(&c, x, x, ex, 2);
    from_mont(&c, x, x);
    *k = nlen;
    to_bytes(x, len, em, nlen);
    return 1;
}

int rsa_verify_pkcs1(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, int hash, const uint8_t *digest,
                     const uint8_t *sig, size_t slen)
{
    static const uint8_t info256[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                       0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
    static const uint8_t info384[] = { 0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                       0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30 };
    static const uint8_t info512[] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                       0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40 };
    const uint8_t       *info = hash == HASH_SHA256 ? info256 : hash == HASH_SHA384 ? info384 : info512;
    const size_t         hlen = hash == HASH_SHA256 ? 32 : hash == HASH_SHA384 ? 48 : 64;
    uint8_t              em[520];
    size_t               k;
    if (!rsa_public(n, nlen, e, elen, sig, slen, em, &k)) {
        return 0;
    }
    const size_t tail = sizeof(info256) + hlen;
    if (k < tail + 11 || em[0] != 0 || em[1] != 1 || em[k - tail - 1] != 0) {
        return 0;
    }
    for (size_t i = 2; i < k - tail - 1; i++) {
        if (em[i] != 0xFF) {
            return 0;
        }
    }
    return memcmp(em + k - tail, info, sizeof(info256)) == 0 && memcmp(em + k - hlen, digest, hlen) == 0;
}

int rsa_verify_pss(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, int hash, const uint8_t *digest,
                   const uint8_t *sig, size_t slen)
{
    uint8_t        em_full[520], db[520];
    size_t         k;
    if (!rsa_public(n, nlen, e, elen, sig, slen, em_full, &k)) {
        return 0;
    }
    while (nlen > 0 && n[0] == 0) {
        n++, nlen--;
    }
    uint32_t mod[NW];
    from_bytes(mod, (int)((nlen + 3) / 4), n, nlen);
    const int      mod_bits = bits_of(mod, (int)((nlen + 3) / 4));
    const int      em_bits  = mod_bits - 1;
    const size_t   em_len   = (size_t)(em_bits + 7) / 8;
    const size_t   hlen     = hash == HASH_SHA256 ? 32 : hash == HASH_SHA384 ? 48 : 64;
    const uint8_t *em       = em_full + (k - em_len);
    if (k - em_len > 1 || (k > em_len && em_full[0] != 0) || em_len < 2 * hlen + 2 || em[em_len - 1] != 0xBC) {
        return 0;
    }
    const size_t   db_len = em_len - hlen - 1;
    const uint8_t *h      = em + db_len;
    const int      unused = (int)(8 * em_len) - em_bits;
    if (unused > 0 && (em[0] >> (8 - unused)) != 0) {
        return 0;
    }
    /* MGF1: the mask, from the hash and a counter. */
    for (uint32_t counter = 0, done = 0; done < db_len; counter++) {
        uint8_t in[64 + 4], out[64];
        memcpy(in, h, hlen);
        in[hlen] = (uint8_t)(counter >> 24), in[hlen + 1] = (uint8_t)(counter >> 16);
        in[hlen + 2] = (uint8_t)(counter >> 8), in[hlen + 3] = (uint8_t)counter;
        hash_of(hash, in, hlen + 4, out);
        for (size_t i = 0; i < hlen && done < db_len; i++, done++) {
            db[done] = em[done] ^ out[i];
        }
    }
    if (unused > 0) {
        db[0] &= (uint8_t)(0xFF >> unused);
    }
    const size_t salt_len = hlen; /* TLS 1.3's PSS: the salt is as long as the hash */
    const size_t ps       = db_len - salt_len - 1;
    for (size_t i = 0; i < ps; i++) {
        if (db[i] != 0) {
            return 0;
        }
    }
    if (db[ps] != 1) {
        return 0;
    }
    uint8_t m[8 + 64 + 64], check[64];
    memset(m, 0, 8);
    memcpy(m + 8, digest, hlen);
    memcpy(m + 8 + hlen, db + db_len - salt_len, salt_len);
    hash_of(hash, m, 8 + hlen + salt_len, check);
    return memcmp(check, h, hlen) == 0;
}

/* -- ECDSA ---------------------------------------------------------------------------------------- */

typedef struct {
    int         bytes;
    const char *p, *b, *gx, *gy, *n; /* hex, big-endian */
} curve_def_t;

static const curve_def_t curves[] = {
    { 32, "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff",
      "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b",
      "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296",
      "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5",
      "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551" },
    { 48,
      "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff",
      "b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef",
      "aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7",
      "3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f",
      "ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973" },
};

#define EW 12 /* words of a P-384 number */

typedef struct {
    uint32_t x[EW], y[EW], z[EW]; /* Jacobian, Montgomery form; z = 0 at infinity */
} point_t;

typedef struct {
    mont_t   fp, fn;
    int      len;
    uint32_t b[EW], three[EW];
} curve_t;

static void from_hex(uint32_t *x, int len, const char *h)
{
    uint8_t      b[64];
    const size_t n = strlen(h) / 2;
    for (size_t i = 0; i < n; i++) {
        const char hi = h[2 * i], lo = h[2 * i + 1];
        b[i] = (uint8_t)(((hi <= '9' ? hi - '0' : hi - 'a' + 10) << 4) | (lo <= '9' ? lo - '0' : lo - 'a' + 10));
    }
    from_bytes(x, len, b, n);
}

static void fmul(const curve_t *c, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    mont_mul(&c->fp, r, a, b);
}

static void fadd(const curve_t *c, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    mod_add(&c->fp, r, a, b);
}

static void fsub(const curve_t *c, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    mod_sub(&c->fp, r, a, b);
}

static void point_double(const curve_t *c, point_t *r, const point_t *p)
{
    const int n = c->len;
    if (is_zero(p->z, n)) {
        *r = *p;
        return;
    }
    uint32_t delta[EW], gamma[EW], beta[EW], alpha[EW], t[EW], u[EW];
    fmul(c, delta, p->z, p->z);
    fmul(c, gamma, p->y, p->y);
    fmul(c, beta, p->x, gamma);
    fsub(c, t, p->x, delta);
    fadd(c, u, p->x, delta);
    fmul(c, alpha, t, u);
    fmul(c, alpha, alpha, c->three); /* a = -3: alpha = 3 (x - delta)(x + delta) */
    point_t o;
    fmul(c, o.x, alpha, alpha);
    fadd(c, t, beta, beta);
    fadd(c, t, t, t);           /* 4 beta */
    fadd(c, u, t, t);           /* 8 beta */
    fsub(c, o.x, o.x, u);
    fadd(c, o.z, p->y, p->z);
    fmul(c, o.z, o.z, o.z);
    fsub(c, o.z, o.z, gamma);
    fsub(c, o.z, o.z, delta);
    fsub(c, t, t, o.x);         /* 4 beta - x3 */
    fmul(c, o.y, alpha, t);
    fmul(c, u, gamma, gamma);
    fadd(c, u, u, u);
    fadd(c, u, u, u);
    fadd(c, u, u, u);           /* 8 gamma^2 */
    fsub(c, o.y, o.y, u);
    *r = o;
}

static void point_add(const curve_t *c, point_t *r, const point_t *p, const point_t *q)
{
    const int n = c->len;
    if (is_zero(p->z, n)) {
        *r = *q;
        return;
    }
    if (is_zero(q->z, n)) {
        *r = *p;
        return;
    }
    uint32_t z1z1[EW], z2z2[EW], u1[EW], u2[EW], s1[EW], s2[EW], h[EW], i[EW], j[EW], rr[EW], v[EW], t[EW];
    fmul(c, z1z1, p->z, p->z);
    fmul(c, z2z2, q->z, q->z);
    fmul(c, u1, p->x, z2z2);
    fmul(c, u2, q->x, z1z1);
    fmul(c, s1, p->y, q->z);
    fmul(c, s1, s1, z2z2);
    fmul(c, s2, q->y, p->z);
    fmul(c, s2, s2, z1z1);
    fsub(c, h, u2, u1);
    fsub(c, rr, s2, s1);
    if (is_zero(h, n)) {
        if (is_zero(rr, n)) {
            point_double(c, r, p);
        } else {
            memset(r, 0, sizeof(*r)); /* p = -q */
        }
        return;
    }
    fadd(c, rr, rr, rr);
    fadd(c, i, h, h);
    fmul(c, i, i, i);
    fmul(c, j, h, i);
    fmul(c, v, u1, i);
    point_t o;
    fmul(c, o.x, rr, rr);
    fsub(c, o.x, o.x, j);
    fsub(c, o.x, o.x, v);
    fsub(c, o.x, o.x, v);
    fsub(c, t, v, o.x);
    fmul(c, o.y, rr, t);
    fmul(c, t, s1, j);
    fadd(c, t, t, t);
    fsub(c, o.y, o.y, t);
    fadd(c, o.z, p->z, q->z);
    fmul(c, o.z, o.z, o.z);
    fsub(c, o.z, o.z, z1z1);
    fsub(c, o.z, o.z, z2z2);
    fmul(c, o.z, o.z, h);
    *r = o;
}

static int curve_setup(curve_t *c, int which)
{
    const curve_def_t *d = &curves[which == CURVE_P256 ? 0 : 1];
    uint32_t           p[EW], n[EW], three[EW] = { 3 };
    c->len = d->bytes / 4;
    from_hex(p, c->len, d->p);
    from_hex(n, c->len, d->n);
    if (!mont_init(&c->fp, p, c->len) || !mont_init(&c->fn, n, c->len)) {
        return 0;
    }
    from_hex(c->b, c->len, d->b);
    to_mont(&c->fp, c->b, c->b);
    to_mont(&c->fp, c->three, three);
    return 1;
}

/* A point from its affine coordinates, if it is on the curve. */
static int point_from(const curve_t *c, point_t *pt, const uint32_t *x, const uint32_t *y)
{
    if (cmp(x, c->fp.m, c->len) >= 0 || cmp(y, c->fp.m, c->len) >= 0) {
        return 0;
    }
    to_mont(&c->fp, pt->x, x);
    to_mont(&c->fp, pt->y, y);
    memcpy(pt->z, c->fp.one, (size_t)c->len * 4);
    uint32_t lhs[EW], rhs[EW], t[EW];
    fmul(c, lhs, pt->y, pt->y);
    fmul(c, rhs, pt->x, pt->x);
    fmul(c, rhs, rhs, pt->x);
    fmul(c, t, pt->x, c->three);
    fsub(c, rhs, rhs, t);
    fadd(c, rhs, rhs, c->b); /* y^2 = x^3 - 3x + b */
    return cmp(lhs, rhs, c->len) == 0;
}

static const curve_t *curve_of(int which)
{
    static curve_t curve[2];
    static int     ready[2];
    const int      ci = which == CURVE_P256 ? 0 : 1;
    if (!ready[ci]) {
        /* Set up aside, then copied: whoever else is here first sees it whole or not at all. */
        curve_t fresh;
        if (!curve_setup(&fresh, which)) {
            return NULL;
        }
        curve[ci] = fresh;
        __asm__ volatile("" ::: "memory");
        ready[ci] = 1;
    }
    return &curve[ci];
}

/* k times p, into affine x and y (out of Montgomery form): 0 at infinity. */
static int scalar_mul(const curve_t *c, const uint32_t *k, const point_t *p, uint32_t *x, uint32_t *y)
{
    const int n = c->len;
    point_t   acc;
    memset(&acc, 0, sizeof(acc));
    for (int i = bits_of(k, n) - 1; i >= 0; i--) {
        point_double(c, &acc, &acc);
        if ((k[i / 32] >> (i % 32)) & 1) {
            point_add(c, &acc, &acc, p);
        }
    }
    if (is_zero(acc.z, n)) {
        return 0;
    }
    uint32_t zi[EW], z2[EW], pm2[EW], two[EW] = { 2 };
    sub_from(pm2, c->fp.m, two, n);
    mont_pow(&c->fp, zi, acc.z, pm2, n);
    fmul(c, z2, zi, zi);
    fmul(c, x, acc.x, z2);
    fmul(c, z2, z2, zi);
    fmul(c, y, acc.y, z2);
    from_mont(&c->fp, x, x);
    from_mont(&c->fp, y, y);
    return 1;
}

void ecdh_p256_public(uint8_t priv[32], uint8_t pub[65])
{
    const curve_t *c = curve_of(CURVE_P256);
    uint32_t       k[EW] = { 0 }, gx[EW], gy[EW], x[EW], y[EW];
    point_t        g;
    from_bytes(k, 8, priv, 32);
    while (cmp(k, c->fn.m, 8) >= 0 || is_zero(k, 8)) {
        k[0] ^= 1; /* in [1, n-1]: almost never needed */
        if (cmp(k, c->fn.m, 8) >= 0) {
            sub_from(k, k, c->fn.m, 8);
        }
    }
    to_bytes(k, 8, priv, 32);
    from_hex(gx, 8, curves[0].gx);
    from_hex(gy, 8, curves[0].gy);
    point_from(c, &g, gx, gy);
    scalar_mul(c, k, &g, x, y);
    pub[0] = 4;
    to_bytes(x, 8, pub + 1, 32);
    to_bytes(y, 8, pub + 33, 32);
}

int ecdh_p256_shared(const uint8_t priv[32], const uint8_t *peer, size_t plen, uint8_t shared[32])
{
    const curve_t *c = curve_of(CURVE_P256);
    uint32_t       k[EW] = { 0 }, px[EW], py[EW], x[EW], y[EW];
    point_t        q;
    if (c == NULL || plen != 65 || peer[0] != 4) {
        return 0;
    }
    from_bytes(k, 8, priv, 32);
    from_bytes(px, 8, peer + 1, 32);
    from_bytes(py, 8, peer + 33, 32);
    if (!point_from(c, &q, px, py) || !scalar_mul(c, k, &q, x, y)) {
        return 0; /* not on the curve: a small-subgroup trick, or garbage */
    }
    to_bytes(x, 8, shared, 32);
    return 1;
}

int ecdsa_verify(int which, const uint8_t *point, size_t plen, const uint8_t *digest, size_t dlen, const uint8_t *r,
                 size_t rlen, const uint8_t *s, size_t slen)
{
    const int      ci = which == CURVE_P256 ? 0 : 1;
    const curve_t *c  = curve_of(which);
    if (c == NULL) {
        return 0;
    }
    const int      n  = c->len;
    const size_t   nb = (size_t)n * 4;
    while (rlen > 0 && r[0] == 0) {
        r++, rlen--;
    }
    while (slen > 0 && s[0] == 0) {
        s++, slen--;
    }
    if (plen != 1 + 2 * nb || point[0] != 4 || rlen > nb || slen > nb) {
        return 0;
    }
    uint32_t rr[EW], ss[EW], e[EW], qx[EW], qy[EW], gx[EW], gy[EW];
    from_bytes(rr, n, r, rlen);
    from_bytes(ss, n, s, slen);
    if (is_zero(rr, n) || is_zero(ss, n) || cmp(rr, c->fn.m, n) >= 0 || cmp(ss, c->fn.m, n) >= 0) {
        return 0;
    }
    /* The digest's leftmost bits, as many as n has; then mod n. */
    from_bytes(e, n, digest, dlen < nb ? dlen : nb);
    if (cmp(e, c->fn.m, n) >= 0) {
        sub_from(e, e, c->fn.m, n);
    }
    from_bytes(qx, n, point + 1, nb);
    from_bytes(qy, n, point + 1 + nb, nb);
    const curve_def_t *d = &curves[ci];
    from_hex(gx, n, d->gx);
    from_hex(gy, n, d->gy);
    point_t q, g, gq, acc;
    if (!point_from(c, &q, qx, qy) || !point_from(c, &g, gx, gy)) {
        return 0;
    }
    /* w = s^-1 mod n (Fermat), u1 = e w, u2 = r w. */
    uint32_t w[EW], nm2[EW], two[EW] = { 2 }, u1[EW], u2[EW], t[EW];
    sub_from(nm2, c->fn.m, two, n);
    to_mont(&c->fn, w, ss);
    mont_pow(&c->fn, w, w, nm2, n);
    to_mont(&c->fn, t, e);
    mont_mul(&c->fn, u1, t, w);
    from_mont(&c->fn, u1, u1);
    to_mont(&c->fn, t, rr);
    mont_mul(&c->fn, u2, t, w);
    from_mont(&c->fn, u2, u2);
    /* u1 G + u2 Q, both at once (Shamir's trick). */
    point_add(c, &gq, &g, &q);
    memset(&acc, 0, sizeof(acc));
    const int top = bits_of(u1, n) > bits_of(u2, n) ? bits_of(u1, n) : bits_of(u2, n);
    for (int i = top - 1; i >= 0; i--) {
        point_double(c, &acc, &acc);
        const int b1 = (u1[i / 32] >> (i % 32)) & 1, b2 = (u2[i / 32] >> (i % 32)) & 1;
        if (b1 && b2) {
            point_add(c, &acc, &acc, &gq);
        } else if (b1) {
            point_add(c, &acc, &acc, &g);
        } else if (b2) {
            point_add(c, &acc, &acc, &q);
        }
    }
    if (is_zero(acc.z, n)) {
        return 0;
    }
    /* x = X / Z^2, back from Montgomery form, mod n: is it r? */
    uint32_t zi[EW], pm2[EW], x[EW];
    sub_from(pm2, c->fp.m, two, n);
    mont_pow(&c->fp, zi, acc.z, pm2, n);
    fmul(c, zi, zi, zi);
    fmul(c, x, acc.x, zi);
    from_mont(&c->fp, x, x);
    if (cmp(x, c->fn.m, n) >= 0) {
        sub_from(x, x, c->fn.m, n);
    }
    return cmp(x, rr, n) == 0;
}
