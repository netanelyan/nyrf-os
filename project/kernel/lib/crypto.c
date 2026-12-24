/* Cryptography for TLS 1.3. See include/kernel/crypto.h.
 *
 * The constants - SHA-2's round constants and starting values, AES's
 * S-box - were computed exactly from their definitions (the fractional
 * parts of the primes' square and cube roots; inversion in GF(2^8) and the
 * affine map), not copied; the code was checked against the RFCs' and
 * NIST's test vectors. */

#include <kernel/crypto.h>
#include <kernel/string.h>

static const uint32_t k256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static const uint32_t h256[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
};

static const uint64_t k512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};

static const uint64_t h512[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
    0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull,
};

static const uint64_t h384[8] = {
    0xcbbb9d5dc1059ed8ull, 0x629a292a367cd507ull, 0x9159015a3070dd17ull, 0x152fecd8f70e5939ull,
    0x67332667ffc00b31ull, 0x8eb44a8768581511ull, 0xdb0c2e0d64f98fa7ull, 0x47b5481dbefa4fa4ull,
};

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint32_t ror32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static uint64_t ror64(uint64_t x, int n)
{
    return (x >> n) | (x << (64 - n));
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p)
{
    return (uint64_t)be32(p) << 32 | be32(p + 4);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* Comparing tags: the time it takes does not say where they differ. */
static int same(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= a[i] ^ b[i];
    }
    return d == 0;
}

/* -- SHA-256 ------------------------------------------------------------------------------- */

static void sha256_block(sha256_t *s, const uint8_t *b)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = be32(b + 4 * i);
    }
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i]              = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], bb = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t t1 = h + (ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25)) + ((e & f) ^ (~e & g)) + k256[i] + w[i];
        const uint32_t t2 = (ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = bb, bb = a, a = t1 + t2;
    }
    s->h[0] += a, s->h[1] += bb, s->h[2] += c, s->h[3] += d;
    s->h[4] += e, s->h[5] += f, s->h[6] += g, s->h[7] += h;
}

void sha256_init(sha256_t *s)
{
    memcpy(s->h, h256, sizeof(s->h));
    s->len = 0;
    s->n   = 0;
}

void sha256_update(sha256_t *s, const void *p, size_t n)
{
    const uint8_t *b = p;
    s->len += n;
    while (n > 0) {
        if (s->n == 0 && n >= 64) {
            sha256_block(s, b);
            b += 64, n -= 64;
            continue;
        }
        const size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, b, k);
        s->n += k, b += k, n -= k;
        if (s->n == 64) {
            sha256_block(s, s->buf);
            s->n = 0;
        }
    }
}

void sha256_final(sha256_t *s, uint8_t out[32])
{
    const uint64_t bits = s->len * 8;
    const uint8_t  one  = 0x80, zero = 0;
    sha256_update(s, &one, 1);
    while (s->n != 56) {
        sha256_update(s, &zero, 1);
    }
    uint8_t l[8];
    for (int i = 0; i < 8; i++) {
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha256_update(s, l, 8);
    for (int i = 0; i < 8; i++) {
        put_be32(out + 4 * i, s->h[i]);
    }
}

void sha256(const void *p, size_t n, uint8_t out[32])
{
    sha256_t s;
    sha256_init(&s);
    sha256_update(&s, p, n);
    sha256_final(&s, out);
}

/* -- SHA-512 and SHA-384 ------------------------------------------------------------------------- */

static void sha512_block(sha512_t *s, const uint8_t *b)
{
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = be64(b + 8 * i);
    }
    for (int i = 16; i < 80; i++) {
        const uint64_t s0 = ror64(w[i - 15], 1) ^ ror64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        const uint64_t s1 = ror64(w[i - 2], 19) ^ ror64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i]              = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = s->h[0], bb = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 80; i++) {
        const uint64_t t1 = h + (ror64(e, 14) ^ ror64(e, 18) ^ ror64(e, 41)) + ((e & f) ^ (~e & g)) + k512[i] + w[i];
        const uint64_t t2 = (ror64(a, 28) ^ ror64(a, 34) ^ ror64(a, 39)) + ((a & bb) ^ (a & c) ^ (bb & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = bb, bb = a, a = t1 + t2;
    }
    s->h[0] += a, s->h[1] += bb, s->h[2] += c, s->h[3] += d;
    s->h[4] += e, s->h[5] += f, s->h[6] += g, s->h[7] += h;
}

void sha512_init(sha512_t *s)
{
    memcpy(s->h, h512, sizeof(s->h));
    s->len = 0, s->n = 0, s->out_len = 64;
}

void sha384_init(sha512_t *s)
{
    memcpy(s->h, h384, sizeof(s->h));
    s->len = 0, s->n = 0, s->out_len = 48;
}

void sha512_update(sha512_t *s, const void *p, size_t n)
{
    const uint8_t *b = p;
    s->len += n;
    while (n > 0) {
        const size_t k = 128 - s->n < n ? 128 - s->n : n;
        memcpy(s->buf + s->n, b, k);
        s->n += k, b += k, n -= k;
        if (s->n == 128) {
            sha512_block(s, s->buf);
            s->n = 0;
        }
    }
}

void sha512_final(sha512_t *s, uint8_t *out)
{
    const uint64_t bits = s->len * 8;
    const uint8_t  one  = 0x80, zero = 0;
    sha512_update(s, &one, 1);
    while (s->n != 112) {
        sha512_update(s, &zero, 1);
    }
    uint8_t l[16] = { 0 };
    for (int i = 0; i < 8; i++) {
        l[8 + i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha512_update(s, l, 16);
    for (int i = 0; i < s->out_len / 8; i++) {
        put_be32(out + 8 * i, (uint32_t)(s->h[i] >> 32));
        put_be32(out + 8 * i + 4, (uint32_t)s->h[i]);
    }
}

/* -- HMAC and HKDF ------------------------------------------------------------------------------- */

void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[32])
{
    uint8_t k[64] = { 0 }, pad[64];
    if (klen > 64) {
        sha256(key, klen, k);
    } else {
        memcpy(k, key, klen);
    }
    sha256_t s;
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x36;
    }
    sha256_init(&s);
    sha256_update(&s, pad, 64);
    sha256_update(&s, msg, n);
    uint8_t inner[32];
    sha256_final(&s, inner);
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x5C;
    }
    sha256_init(&s);
    sha256_update(&s, pad, 64);
    sha256_update(&s, inner, 32);
    sha256_final(&s, out);
}

void hkdf_extract(const uint8_t *salt, size_t slen, const uint8_t *ikm, size_t ilen, uint8_t prk[32])
{
    static const uint8_t zeros[32];
    hmac_sha256(slen > 0 ? salt : zeros, slen > 0 ? slen : 32, ikm, ilen, prk);
}

void hkdf_expand(const uint8_t prk[32], const uint8_t *info, size_t ilen, uint8_t *out, size_t olen)
{
    uint8_t t[32], msg[32 + 256 + 1];
    size_t  tlen = 0, done = 0;
    for (uint8_t i = 1; done < olen && ilen <= 256; i++) {
        memcpy(msg, t, tlen);
        memcpy(msg + tlen, info, ilen);
        msg[tlen + ilen] = i;
        hmac_sha256(prk, 32, msg, tlen + ilen + 1, t);
        tlen           = 32;
        const size_t k = olen - done < 32 ? olen - done : 32;
        memcpy(out + done, t, k);
        done += k;
    }
}

/* -- X25519 -------------------------------------------------------------------------------------- */

/* A number mod 2^255 - 19 in sixteen limbs of 16 bits, each kept in 64. */
typedef int64_t gf[16];

static void carry(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        const int64_t c = o[i] >> 16;
        if (i < 15) {
            o[i + 1] += c - 1;
        } else {
            o[0] += 38 * (c - 1); /* 2^256 = 38 */
        }
        o[i] -= c * 65536;
    }
}

static void cswap(gf p, gf q, int64_t b)
{
    const int64_t c = ~(b - 1);
    for (int i = 0; i < 16; i++) {
        const int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack(uint8_t o[32], const gf n)
{
    gf m, t;
    memcpy(t, n, sizeof(gf));
    carry(t);
    carry(t);
    carry(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xFFED;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xFFFF - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xFFFF;
        }
        m[15]           = t[15] - 0x7FFF - ((m[14] >> 16) & 1);
        const int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xFFFF;
        cswap(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i]     = (uint8_t)t[i];
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void unpack(gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; i++) {
        o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7FFF;
}

static void add(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] + b[i];
    }
}

static void sub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] - b[i];
    }
}

static void mul(gf o, const gf a, const gf b)
{
    int64_t t[31] = { 0 };
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 16; j++) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; i++) {
        t[i] += 38 * t[i + 16];
    }
    memcpy(o, t, sizeof(gf));
    carry(o);
    carry(o);
}

static void inverse(gf o, const gf i)
{
    gf c;
    memcpy(c, i, sizeof(gf));
    for (int a = 253; a >= 0; a--) { /* i^(p - 2) */
        mul(c, c, c);
        if (a != 2 && a != 4) {
            mul(c, c, i);
        }
    }
    memcpy(o, c, sizeof(gf));
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    static const gf k121665 = { 0xDB41, 1 };
    uint8_t         z[32];
    gf              x, a, b, c, d, e, f;
    memcpy(z, scalar, 32);
    z[31] = (uint8_t)((z[31] & 127) | 64);
    z[0] &= 248;
    unpack(x, point);
    memcpy(b, x, sizeof(gf));
    memset(a, 0, sizeof(gf));
    memset(c, 0, sizeof(gf));
    memset(d, 0, sizeof(gf));
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; i--) { /* the Montgomery ladder */
        const int64_t r = (z[i >> 3] >> (i & 7)) & 1;
        cswap(a, b, r);
        cswap(c, d, r);
        add(e, a, c);
        sub(a, a, c);
        add(c, b, d);
        sub(b, b, d);
        mul(d, e, e);
        mul(f, a, a);
        mul(a, c, a);
        mul(c, b, e);
        add(e, a, c);
        sub(a, a, c);
        mul(b, a, a);
        sub(c, d, f);
        mul(a, c, k121665);
        add(a, a, d);
        mul(c, c, a);
        mul(a, d, f);
        mul(d, b, x);
        mul(b, e, e);
        cswap(a, b, r);
        cswap(c, d, r);
    }
    inverse(c, c);
    mul(a, a, c);
    pack(out, a);
}

void x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t nine[32] = { 9 };
    x25519(out, scalar, nine);
}

/* -- ChaCha20-Poly1305 ---------------------------------------------------------------------------- */

#define QR(a, b, c, d)                                  \
    a += b, d ^= a, d = (d << 16) | (d >> 16);          \
    c += d, b ^= c, b = (b << 12) | (b >> 20);          \
    a += b, d ^= a, d = (d << 8) | (d >> 24);           \
    c += d, b ^= c, b = (b << 7) | (b >> 25)

static void chacha_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t s[16], x[16];
    s[0] = 0x61707865, s[1] = 0x3320646e, s[2] = 0x79622d32, s[3] = 0x6b206574; /* "expand 32-byte k" */
    for (int i = 0; i < 8; i++) {
        s[4 + i] = le32(key + 4 * i);
    }
    s[12] = counter;
    for (int i = 0; i < 3; i++) {
        s[13 + i] = le32(nonce + 4 * i);
    }
    memcpy(x, s, sizeof(x));
    for (int r = 0; r < 10; r++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) {
        put_le32(out + 4 * i, x[i] + s[i]);
    }
}

static void chacha_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], const uint8_t *in,
                       uint8_t *out, size_t n)
{
    uint8_t ks[64];
    for (size_t at = 0; at < n; at += 64, counter++) {
        chacha_block(key, counter, nonce, ks);
        const size_t k = n - at < 64 ? n - at : 64;
        for (size_t i = 0; i < k; i++) {
            out[at + i] = in[at + i] ^ ks[i];
        }
    }
}

typedef struct {
    uint32_t r[5], s[4], h[5];
} poly_t;

static void poly_init(poly_t *p, const uint8_t key[32])
{
    p->r[0] = le32(key) & 0x3FFFFFF;
    p->r[1] = (le32(key + 3) >> 2) & 0x3FFFF03;
    p->r[2] = (le32(key + 6) >> 4) & 0x3FFC0FF;
    p->r[3] = (le32(key + 9) >> 6) & 0x3F03FFF;
    p->r[4] = (le32(key + 12) >> 8) & 0x00FFFFF;
    for (int i = 0; i < 4; i++) {
        p->s[i] = le32(key + 16 + 4 * i);
    }
    memset(p->h, 0, sizeof(p->h));
}

/* Whole 16-byte blocks; a short last one is zero-padded, as the AEAD pads. */
static void poly_blocks(poly_t *p, const uint8_t *m, size_t n)
{
    const uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
    const uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t       h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
    for (size_t at = 0; at < n; at += 16) {
        uint8_t        blk[16] = { 0 };
        const uint8_t *b       = m + at;
        if (n - at < 16) {
            memcpy(blk, m + at, n - at);
            b = blk;
        }
        h0 += le32(b) & 0x3FFFFFF;
        h1 += (le32(b + 3) >> 2) & 0x3FFFFFF;
        h2 += (le32(b + 6) >> 4) & 0x3FFFFFF;
        h3 += (le32(b + 9) >> 6) & 0x3FFFFFF;
        h4 += (le32(b + 12) >> 8) | (1u << 24);
        const uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        uint64_t       d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t       d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t       d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t       d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
        uint32_t       c  = (uint32_t)(d0 >> 26);
        h0                = (uint32_t)d0 & 0x3FFFFFF;
        d1 += c, c = (uint32_t)(d1 >> 26), h1 = (uint32_t)d1 & 0x3FFFFFF;
        d2 += c, c = (uint32_t)(d2 >> 26), h2 = (uint32_t)d2 & 0x3FFFFFF;
        d3 += c, c = (uint32_t)(d3 >> 26), h3 = (uint32_t)d3 & 0x3FFFFFF;
        d4 += c, c = (uint32_t)(d4 >> 26), h4 = (uint32_t)d4 & 0x3FFFFFF;
        h0 += c * 5, c = h0 >> 26, h0 &= 0x3FFFFFF;
        h1 += c;
    }
    p->h[0] = h0, p->h[1] = h1, p->h[2] = h2, p->h[3] = h3, p->h[4] = h4;
}

static void poly_finish(poly_t *p, uint8_t tag[16])
{
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c;
    c = h1 >> 26, h1 &= 0x3FFFFFF, h2 += c;
    c = h2 >> 26, h2 &= 0x3FFFFFF, h3 += c;
    c = h3 >> 26, h3 &= 0x3FFFFFF, h4 += c;
    c = h4 >> 26, h4 &= 0x3FFFFFF, h0 += c * 5;
    c = h0 >> 26, h0 &= 0x3FFFFFF, h1 += c;
    uint32_t g0 = h0 + 5;
    c           = g0 >> 26, g0 &= 0x3FFFFFF;
    uint32_t g1 = h1 + c;
    c           = g1 >> 26, g1 &= 0x3FFFFFF;
    uint32_t g2 = h2 + c;
    c           = g2 >> 26, g2 &= 0x3FFFFFF;
    uint32_t g3 = h3 + c;
    c           = g3 >> 26, g3 &= 0x3FFFFFF;
    uint32_t g4 = h4 + c - (1u << 26);
    uint32_t mask = (g4 >> 31) - 1; /* all ones if h >= 2^130 - 5: take g */
    g0 &= mask, g1 &= mask, g2 &= mask, g3 &= mask, g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0, h1 = (h1 & mask) | g1, h2 = (h2 & mask) | g2, h3 = (h3 & mask) | g3, h4 = (h4 & mask) | g4;
    const uint32_t w0 = h0 | (h1 << 26), w1 = (h1 >> 6) | (h2 << 20), w2 = (h2 >> 12) | (h3 << 14), w3 = (h3 >> 18) | (h4 << 8);
    uint64_t f = (uint64_t)w0 + p->s[0];
    put_le32(tag, (uint32_t)f);
    f = (uint64_t)w1 + p->s[1] + (f >> 32);
    put_le32(tag + 4, (uint32_t)f);
    f = (uint64_t)w2 + p->s[2] + (f >> 32);
    put_le32(tag + 8, (uint32_t)f);
    f = (uint64_t)w3 + p->s[3] + (f >> 32);
    put_le32(tag + 12, (uint32_t)f);
}

static void chacha_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                       const uint8_t *ct, size_t n, uint8_t tag[16])
{
    uint8_t otk[64];
    chacha_block(key, 0, nonce, otk);
    poly_t p;
    poly_init(&p, otk);
    poly_blocks(&p, aad, alen);
    poly_blocks(&p, ct, n);
    uint8_t lens[16];
    put_le32(lens, (uint32_t)alen);
    put_le32(lens + 4, (uint32_t)((uint64_t)alen >> 32));
    put_le32(lens + 8, (uint32_t)n);
    put_le32(lens + 12, (uint32_t)((uint64_t)n >> 32));
    poly_blocks(&p, lens, 16);
    poly_finish(&p, tag);
}

void chacha20poly1305_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                           const uint8_t *in, size_t n, uint8_t *out)
{
    chacha_xor(key, 1, nonce, in, out, n);
    chacha_tag(key, nonce, aad, alen, out, n, out + n);
}

int chacha20poly1305_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                          const uint8_t *in, size_t n, uint8_t *out)
{
    if (n < 16) {
        return 0;
    }
    uint8_t tag[16];
    chacha_tag(key, nonce, aad, alen, in, n - 16, tag);
    if (!same(tag, in + n - 16, 16)) {
        return 0;
    }
    chacha_xor(key, 1, nonce, in, out, n - 16);
    return 1;
}

/* -- AES-128-GCM -------------------------------------------------------------------------------------- */

static uint8_t xtime(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1B));
}

static void aes_encrypt(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) {
        s[i] = in[i] ^ (uint8_t)(rk[i / 4] >> (24 - 8 * (i % 4)));
    }
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) { /* SubBytes and ShiftRows together */
            t[i] = sbox[s[(i + 4 * (i % 4)) % 16]];
        }
        if (round < 10) {
            for (int c = 0; c < 4; c++) { /* MixColumns */
                uint8_t *col = t + 4 * c;
                const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3], all = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= all ^ xtime(a0 ^ a1);
                col[1] ^= all ^ xtime(a1 ^ a2);
                col[2] ^= all ^ xtime(a2 ^ a3);
                col[3] ^= all ^ xtime(a3 ^ a0);
            }
        }
        for (int i = 0; i < 16; i++) {
            s[i] = t[i] ^ (uint8_t)(rk[4 * round + i / 4] >> (24 - 8 * (i % 4)));
        }
    }
    memcpy(out, s, 16);
}

static void aes_expand(uint32_t rk[44], const uint8_t key[16])
{
    static const uint8_t rcon[10] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36 };
    for (int i = 0; i < 4; i++) {
        rk[i] = be32(key + 4 * i);
    }
    for (int i = 4; i < 44; i++) {
        uint32_t t = rk[i - 1];
        if (i % 4 == 0) {
            t = (uint32_t)sbox[(t >> 16) & 255] << 24 | (uint32_t)sbox[(t >> 8) & 255] << 16 |
                (uint32_t)sbox[t & 255] << 8 | sbox[t >> 24];
            t ^= (uint32_t)rcon[i / 4 - 1] << 24;
        }
        rk[i] = rk[i - 4] ^ t;
    }
}

/* x times y in GF(2^128), GCM's bit order. */
static void gf_mul(uint8_t x[16], const uint8_t y[16])
{
    uint64_t       zh = 0, zl = 0, vh = be64(y), vl = be64(y + 8);
    const uint64_t xh = be64(x), xl = be64(x + 8);
    for (int i = 0; i < 128; i++) {
        const uint64_t bit = i < 64 ? (xh >> (63 - i)) & 1 : (xl >> (127 - i)) & 1;
        const uint64_t m   = 0 - bit;
        zh ^= vh & m;
        zl ^= vl & m;
        const uint64_t lsb = vl & 1;
        vl                 = (vl >> 1) | (vh << 63);
        vh                 = (vh >> 1) ^ ((0 - lsb) & 0xE100000000000000ull);
    }
    put_be32(x, (uint32_t)(zh >> 32)), put_be32(x + 4, (uint32_t)zh);
    put_be32(x + 8, (uint32_t)(zl >> 32)), put_be32(x + 12, (uint32_t)zl);
}

static void ghash(const uint8_t h[16], uint8_t y[16], const uint8_t *p, size_t n)
{
    for (size_t at = 0; at < n; at += 16) {
        const size_t k = n - at < 16 ? n - at : 16;
        for (size_t i = 0; i < k; i++) {
            y[i] ^= p[at + i];
        }
        gf_mul(y, h);
    }
}

void aes128ctr_init(aes128ctr_t *c, const uint8_t key[16], const uint8_t iv[16])
{
    aes_expand(c->rk, key);
    memcpy(c->ctr, iv, 16);
    c->used = 16;
}

void aes128ctr_xor(aes128ctr_t *c, uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (c->used == 16) {
            aes_encrypt(c->rk, c->ctr, c->ks);
            for (int k = 15; k >= 0 && ++c->ctr[k] == 0; k--) {
            }
            c->used = 0;
        }
        data[i] ^= c->ks[c->used++];
    }
}

void aes128gcm_init(aes128gcm_t *g, const uint8_t key[16])
{
    static const uint8_t zero[16];
    aes_expand(g->rk, key);
    aes_encrypt(g->rk, zero, g->h);
}

static void gcm_ctr(const aes128gcm_t *g, const uint8_t nonce[12], const uint8_t *in, uint8_t *out, size_t n)
{
    uint8_t ctr[16], ks[16];
    memcpy(ctr, nonce, 12);
    for (size_t at = 0, c = 2; at < n; at += 16, c++) {
        put_be32(ctr + 12, (uint32_t)c);
        aes_encrypt(g->rk, ctr, ks);
        const size_t k = n - at < 16 ? n - at : 16;
        for (size_t i = 0; i < k; i++) {
            out[at + i] = in[at + i] ^ ks[i];
        }
    }
}

static void gcm_tag(const aes128gcm_t *g, const uint8_t nonce[12], const uint8_t *aad, size_t alen, const uint8_t *ct,
                    size_t n, uint8_t tag[16])
{
    uint8_t y[16] = { 0 }, lens[16], j0[16], ek[16];
    ghash(g->h, y, aad, alen);
    ghash(g->h, y, ct, n);
    put_be32(lens, (uint32_t)((uint64_t)alen * 8 >> 32));
    put_be32(lens + 4, (uint32_t)(alen * 8));
    put_be32(lens + 8, (uint32_t)((uint64_t)n * 8 >> 32));
    put_be32(lens + 12, (uint32_t)(n * 8));
    ghash(g->h, y, lens, 16);
    memcpy(j0, nonce, 12);
    put_be32(j0 + 12, 1);
    aes_encrypt(g->rk, j0, ek);
    for (int i = 0; i < 16; i++) {
        tag[i] = y[i] ^ ek[i];
    }
}

void aes128gcm_seal(const aes128gcm_t *g, const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                    const uint8_t *in, size_t n, uint8_t *out)
{
    gcm_ctr(g, nonce, in, out, n);
    gcm_tag(g, nonce, aad, alen, out, n, out + n);
}

int aes128gcm_open(const aes128gcm_t *g, const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                   const uint8_t *in, size_t n, uint8_t *out)
{
    if (n < 16) {
        return 0;
    }
    uint8_t tag[16];
    gcm_tag(g, nonce, aad, alen, in, n - 16, tag);
    if (!same(tag, in + n - 16, 16)) {
        return 0;
    }
    gcm_ctr(g, nonce, in, out, n - 16);
    return 1;
}

/* -- randomness ----------------------------------------------------------------------------------- */

#ifndef CRYPTO_HOST_TEST
#include <kernel/cpu.h>
#include <kernel/timer.h>

static int rdrand64(uint64_t *v)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(c & (1u << 30))) {
        return 0;
    }
    uint8_t ok;
    __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
    return ok;
}

void random_bytes(void *out, size_t n)
{
    static uint8_t  pool[32];
    static uint64_t counter;
    uint8_t        *o = out;
    while (n > 0) {
        /* The pool, a counter, the TSC now, and RDRAND if there is one, hashed. */
        uint64_t mix[6] = { counter++, rdtsc(), timer_now_ns(), 0, 0, 0 };
        rdrand64(&mix[3]);
        rdrand64(&mix[4]);
        mix[5] = rdtsc();
        sha256_t s;
        sha256_init(&s);
        sha256_update(&s, pool, 32);
        sha256_update(&s, mix, sizeof(mix));
        uint8_t block[32];
        sha256_final(&s, block);
        sha256(block, 32, pool); /* the pool moves on: what was handed out cannot be found from it */
        const size_t k = n < 16 ? n : 16;
        memcpy(o, block, k);
        o += k;
        n -= k;
    }
}
#endif

/* -- MD5 ------------------------------------------------------------------------------------------ */

static uint32_t rotl32(uint32_t x, int k)
{
    return x << k | x >> (32 - k);
}

static void md5_block(md5_t *m, const uint8_t *p)
{
    /* The sines' constants, and each round's shifts. */
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const int R[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    uint32_t         w[16];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;
    }
    uint32_t a = m->h[0], b = m->h[1], c = m->h[2], d = m->h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int      g;
        if (i < 16) {
            f = (b & c) | (~b & d), g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d, g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d), g = (7 * i) & 15;
        }
        const uint32_t t = d;
        d                = c;
        c                = b;
        b                = b + rotl32(a + f + K[i] + w[g], R[(i / 16) * 4 + (i & 3)]);
        a                = t;
    }
    m->h[0] += a, m->h[1] += b, m->h[2] += c, m->h[3] += d;
}

void md5_init(md5_t *m)
{
    m->h[0] = 0x67452301, m->h[1] = 0xefcdab89, m->h[2] = 0x98badcfe, m->h[3] = 0x10325476;
    m->len  = 0;
    m->used = 0;
}

void md5_update(md5_t *m, const void *data, size_t n)
{
    const uint8_t *p = data;
    m->len += n;
    while (n > 0) {
        const size_t k = 64 - m->used < n ? 64 - m->used : n;
        memcpy(m->buf + m->used, p, k);
        m->used += k, p += k, n -= k;
        if (m->used == 64) {
            md5_block(m, m->buf);
            m->used = 0;
        }
    }
}

void md5_final(md5_t *m, uint8_t out[16])
{
    const uint64_t bits = m->len * 8;
    const uint8_t  one  = 0x80, zero = 0;
    md5_update(m, &one, 1);
    while (m->used != 56) {
        md5_update(m, &zero, 1);
    }
    uint8_t l[8];
    for (int i = 0; i < 8; i++) {
        l[i] = (uint8_t)(bits >> (8 * i));
    }
    md5_update(m, l, 8);
    for (int i = 0; i < 4; i++) {
        for (int k = 0; k < 4; k++) {
            out[4 * i + k] = (uint8_t)(m->h[i] >> (8 * k));
        }
    }
}

/* -- SHA-1, for Wi-Fi ------------------------------------------------------------------------------ */

static void sha1_block(sha1_t *s, const uint8_t *b)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = be32(b + 4 * i);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = s->h[0], bb = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (bb & c) | (~bb & d), k = 0x5A827999;
        } else if (i < 40) {
            f = bb ^ c ^ d, k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (bb & c) | (bb & d) | (c & d), k = 0x8F1BBCDC;
        } else {
            f = bb ^ c ^ d, k = 0xCA62C1D6;
        }
        const uint32_t t = rotl32(a, 5) + f + e + k + w[i];
        e = d, d = c, c = rotl32(bb, 30), bb = a, a = t;
    }
    s->h[0] += a, s->h[1] += bb, s->h[2] += c, s->h[3] += d, s->h[4] += e;
}

void sha1_init(sha1_t *s)
{
    static const uint32_t h0[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    memcpy(s->h, h0, sizeof(s->h));
    s->len = 0;
    s->n   = 0;
}

void sha1_update(sha1_t *s, const void *p, size_t n)
{
    const uint8_t *b = p;
    s->len += n;
    while (n > 0) {
        if (s->n == 0 && n >= 64) {
            sha1_block(s, b);
            b += 64, n -= 64;
            continue;
        }
        const size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, b, k);
        s->n += k, b += k, n -= k;
        if (s->n == 64) {
            sha1_block(s, s->buf);
            s->n = 0;
        }
    }
}

void sha1_final(sha1_t *s, uint8_t out[20])
{
    /* The padding in place, not a byte at a time: PBKDF2 finishes 8192
     * of these for one passphrase. */
    const uint64_t bits = s->len * 8;
    s->buf[s->n++]      = 0x80;
    if (s->n > 56) {
        memset(s->buf + s->n, 0, 64 - s->n);
        sha1_block(s, s->buf);
        s->n = 0;
    }
    memset(s->buf + s->n, 0, 56 - s->n);
    for (int i = 0; i < 8; i++) {
        s->buf[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha1_block(s, s->buf);
    for (int i = 0; i < 5; i++) {
        put_be32(out + 4 * i, s->h[i]);
    }
}

void sha1(const void *p, size_t n, uint8_t out[20])
{
    sha1_t s;
    sha1_init(&s);
    sha1_update(&s, p, n);
    sha1_final(&s, out);
}

void hmac_sha1(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[20])
{
    uint8_t k[64] = { 0 }, pad[64];
    if (klen > 64) {
        sha1(key, klen, k);
    } else {
        memcpy(k, key, klen);
    }
    sha1_t s;
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x36;
    }
    sha1_init(&s);
    sha1_update(&s, pad, 64);
    sha1_update(&s, msg, n);
    uint8_t inner[20];
    sha1_final(&s, inner);
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x5C;
    }
    sha1_init(&s);
    sha1_update(&s, pad, 64);
    sha1_update(&s, inner, 20);
    sha1_final(&s, out);
}

/* -- AES-128 a block at a time, for Wi-Fi ---------------------------------------------------------- */

static uint8_t inv_sbox[256];
static int     inv_sbox_ready;

void aes128_init(aes128_t *a, const uint8_t key[16])
{
    if (!inv_sbox_ready) {
        /* The inverse S-box, from the S-box: the same table, read backwards. */
        for (int i = 0; i < 256; i++) {
            inv_sbox[sbox[i]] = (uint8_t)i;
        }
        inv_sbox_ready = 1;
    }
    aes_expand(a->rk, key);
}

void aes128_encrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16])
{
    aes_encrypt(a->rk, in, out);
}

void aes128_decrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16])
{
    const uint32_t *rk = a->rk;
    uint8_t         s[16];
    for (int i = 0; i < 16; i++) {
        s[i] = in[i] ^ (uint8_t)(rk[40 + i / 4] >> (24 - 8 * (i % 4)));
    }
    for (int round = 9; round >= 0; round--) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) { /* InvShiftRows and InvSubBytes together */
            t[i] = inv_sbox[s[(i + 16 - 4 * (i % 4)) % 16]];
        }
        for (int i = 0; i < 16; i++) {
            t[i] ^= (uint8_t)(rk[4 * round + i / 4] >> (24 - 8 * (i % 4)));
        }
        if (round > 0) {
            /* InvMixColumns, as a step of its own and then MixColumns:
             * {0e,0b,0d,09} is {02,03,01,01} times {05,00,04,00}. */
            for (int c = 0; c < 4; c++) {
                uint8_t      *col = t + 4 * c;
                const uint8_t u = xtime(xtime(col[0] ^ col[2])), v = xtime(xtime(col[1] ^ col[3]));
                col[0] ^= u, col[1] ^= v, col[2] ^= u, col[3] ^= v;
                const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3], all = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= all ^ xtime(a0 ^ a1);
                col[1] ^= all ^ xtime(a1 ^ a2);
                col[2] ^= all ^ xtime(a2 ^ a3);
                col[3] ^= all ^ xtime(a3 ^ a0);
            }
        }
        memcpy(s, t, 16);
    }
    memcpy(out, s, 16);
}
