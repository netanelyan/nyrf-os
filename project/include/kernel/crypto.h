/* Cryptography, for TLS 1.3 (kernel/lib/crypto.c): written here, from the
 * specifications, and checked against their test vectors.
 *
 *   SHA-256, SHA-384, SHA-512 (FIPS 180-4); HMAC and HKDF over SHA-256
 *   X25519 (RFC 7748): the key exchange
 *   ChaCha20-Poly1305 (RFC 8439) and AES-128-GCM (FIPS 197, SP 800-38D):
 *   the record ciphers
 *
 * Integers only. Table-based AES is not constant-time - a cache-timing
 * attack needs code running beside it on this machine - and X25519 is the
 * Montgomery ladder with constant-time swaps. */
#ifndef NYRF_CRYPTO_H
#define NYRF_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t  buf[64];
    size_t   n;
} sha256_t;

void sha256_init(sha256_t *s);
void sha256_update(sha256_t *s, const void *p, size_t n);
void sha256_final(sha256_t *s, uint8_t out[32]); /* s is used up */
void sha256(const void *p, size_t n, uint8_t out[32]);

typedef struct {
    uint64_t h[8];
    uint64_t len;
    uint8_t  buf[128];
    size_t   n;
    int      out_len; /* 48 for SHA-384, 64 for SHA-512 */
} sha512_t;

void sha512_init(sha512_t *s);
void sha384_init(sha512_t *s);
void sha512_update(sha512_t *s, const void *p, size_t n);
void sha512_final(sha512_t *s, uint8_t *out);

/* MD5 (RFC 1321): not for security - FLAC files carry one of their audio. */
typedef struct {
    uint32_t h[4];
    uint64_t len;
    uint8_t  buf[64];
    size_t   used;
} md5_t;
void md5_init(md5_t *m);
void md5_update(md5_t *m, const void *p, size_t n);
void md5_final(md5_t *m, uint8_t out[16]);

void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t n, uint8_t out[32]);
void hkdf_extract(const uint8_t *salt, size_t slen, const uint8_t *ikm, size_t ilen, uint8_t prk[32]);
void hkdf_expand(const uint8_t prk[32], const uint8_t *info, size_t ilen, uint8_t *out, size_t olen);

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_base(uint8_t out[32], const uint8_t scalar[32]); /* scalar times 9 */

/* AEADs: seal writes n bytes of ciphertext and a 16-byte tag after them;
 * open checks the tag (1) or fails (0), and writes the plaintext only then. */
void chacha20poly1305_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                           const uint8_t *in, size_t n, uint8_t *out);
int  chacha20poly1305_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                           const uint8_t *in, size_t n, uint8_t *out); /* n includes the tag */

typedef struct {
    uint32_t rk[44];
    uint8_t  h[16]; /* GHASH's key: AES of zeros */
} aes128gcm_t;

void aes128gcm_init(aes128gcm_t *g, const uint8_t key[16]);
void aes128gcm_seal(const aes128gcm_t *g, const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                    const uint8_t *in, size_t n, uint8_t *out);
int  aes128gcm_open(const aes128gcm_t *g, const uint8_t nonce[12], const uint8_t *aad, size_t alen,
                    const uint8_t *in, size_t n, uint8_t *out); /* n includes the tag */

/* Random bytes: the TSC's low bits across timer interrupts, and RDRAND
 * when the processor has it, through SHA-256. */
/* AES-128 in counter mode, as SSH's aes128-ctr: the whole 16-byte IV is the
 * counter, big-endian, and the stream runs on across calls. Encrypting and
 * decrypting are the same XOR, in place. */
typedef struct {
    uint32_t rk[44];
    uint8_t  ctr[16], ks[16];
    int      used; /* of ks */
} aes128ctr_t;
void aes128ctr_init(aes128ctr_t *c, const uint8_t key[16], const uint8_t iv[16]);
void aes128ctr_xor(aes128ctr_t *c, uint8_t *data, size_t n);

void random_bytes(void *out, size_t n);

#endif /* NYRF_CRYPTO_H */
