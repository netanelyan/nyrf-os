/* Certificates. See include/kernel/x509.h. */

#include <kernel/x509.h>

static const char *why = "certificates are not checked yet";

int x509_check_server(const uint8_t *list, size_t len, const char *host, const uint8_t alg[2], const uint8_t *sig,
                      size_t siglen, const uint8_t th[32])
{
    (void)list, (void)len, (void)host, (void)alg, (void)sig, (void)siglen, (void)th;
    return -1;
}

const char *x509_why(void)
{
    return why;
}
