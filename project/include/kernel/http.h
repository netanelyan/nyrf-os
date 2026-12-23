/* HTTP/1.1 and URLs (kernel/net/http.c), over TCP or TLS 1.3 (tls.c).
 *
 * One request per connection ("Connection: close"): the body is everything
 * up to the end of the stream, or Content-Length, or the last chunk. Bodies
 * come back decoded - chunked and gzip undone - and redirects are followed,
 * up to eight. Called from a task that may wait: it blocks until the answer
 * is in, or its time is up. */
#ifndef NYRF_HTTP_H
#define NYRF_HTTP_H

#include <stddef.h>
#include <stdint.h>

#define URL_MAX 1024

typedef struct {
    char     scheme[8]; /* "http" or "https" */
    char     host[128];
    uint16_t port;
    char     path[URL_MAX]; /* from the first '/', the query included, the fragment not */
} url_t;

/* An absolute http or https URL into its parts: 1, or 0 if it is not one. */
int url_parse(const char *s, url_t *u);
/* ref, as a link on the page at base would take it: into out. 1, or 0 if
 * it goes nowhere this can follow (mailto:, javascript:). */
int url_resolve(const char *base, const char *ref, char *out, size_t cap);
void url_format(const url_t *u, char *out, size_t cap);

typedef struct {
    int      status;          /* 200; 0 if no answer came */
    char     type[64];        /* Content-Type, in lower case, without its parameters */
    char     url[URL_MAX];    /* where it was in the end, after redirects */
    uint8_t *body;            /* kmalloc'd, with a 0 after it; http_free() gives it back */
    size_t   len;
    int      secure;          /* by TLS */
    int      verified;        /* the server's certificate checked (see tls.c) */
    char     trust[96];       /* if not: why not (x509_why) */
    char     error[128];      /* why there is no answer */
    uint64_t ms;              /* how long it took */
} http_response_t;

#define HTTP_GET  0
#define HTTP_POST 1

/* A GET (or a POST of form, application/x-www-form-urlencoded). 0, or -1
 * and r->error says why. At most max bytes of body. */
int  http_request(int method, const char *url, const char *form, http_response_t *r, size_t max, uint64_t timeout_ms);
void http_free(http_response_t *r);

/* -- TLS 1.3 (tls.c) ---------------------------------------------------------------------- */

typedef struct tls tls_t;

/* A TLS 1.3 session over the TCP connection sock, for host: NULL and why
 * into err if the handshake fails. */
tls_t  *tls_connect(int sock, const char *host, char *err, size_t errcap, uint64_t timeout_ms);
int64_t tls_write(tls_t *t, const void *data, size_t len);
int64_t tls_read(tls_t *t, void *buf, size_t cap, uint64_t timeout_ms); /* 0 at the end */
int     tls_verified(const tls_t *t);
const char *tls_cipher(const tls_t *t);
void    tls_close(tls_t *t); /* close_notify, and the session freed; not the TCP connection */

#endif /* NYRF_HTTP_H */
