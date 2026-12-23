/* Certificates (kernel/net/x509.c): is the server the one it says it is?
 *
 * The chain a TLS server sends is checked the way browsers check it: each
 * certificate signed by the next, the last by one of the root authorities
 * this kernel carries; the first naming the host (its subjectAltName,
 * wildcards one label deep), every one within its dates; and the server's
 * CertificateVerify signature, over the handshake, made with the first
 * one's key. Keys: RSA (PKCS#1 v1.5 and PSS) and ECDSA on P-256 and P-384,
 * with SHA-256, -384 and -512. */
#ifndef NYRF_X509_H
#define NYRF_X509_H

#include <stddef.h>
#include <stdint.h>

/* list: the Certificate message's body, after its 4-byte header. alg, sig:
 * the CertificateVerify's. th: the transcript's hash it signs. 0 if all of
 * it checks out; otherwise negative, and x509_why() says what did not. */
int         x509_check_server(const uint8_t *list, size_t len, const char *host, const uint8_t alg[2],
                              const uint8_t *sig, size_t siglen, const uint8_t th[32]);
const char *x509_why(void);

#endif /* NYRF_X509_H */
