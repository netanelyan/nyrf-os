/* Public-key signatures, verified (kernel/lib/pubkey.c): what X.509 and
 * TLS sign with.
 *
 *   RSA, PKCS#1 v1.5 and PSS (RFC 8017), keys up to 4096 bits
 *   ECDSA on P-256 and P-384 (FIPS 186-4, SEC 1)
 *
 * Over a bignum of 32-bit words with Montgomery multiplication. Only
 * verification, so only public numbers: nothing here needs to be constant
 * time. Numbers in and out are big-endian bytes, as DER has them. */
#ifndef NYRF_PUBKEY_H
#define NYRF_PUBKEY_H

#include <stddef.h>
#include <stdint.h>

#define HASH_SHA256 1
#define HASH_SHA384 2
#define HASH_SHA512 3

#define CURVE_P256 1
#define CURVE_P384 2

/* The digest of data by hash, into out: its length. */
size_t hash_of(int hash, const void *data, size_t len, uint8_t *out);

/* 1 if sig is the signature over the digest (hash_of's) by the key (n, e). */
int rsa_verify_pkcs1(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, int hash, const uint8_t *digest,
                     const uint8_t *sig, size_t slen);
int rsa_verify_pss(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, int hash, const uint8_t *digest,
                   const uint8_t *sig, size_t slen);

/* point: the uncompressed public key, 04 || x || y. sig: r and s. */
int ecdsa_verify(int curve, const uint8_t *point, size_t plen, const uint8_t *digest, size_t dlen, const uint8_t *r,
                 size_t rlen, const uint8_t *s, size_t slen);

#endif /* NYRF_PUBKEY_H */
