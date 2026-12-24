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
    char    *head;            /* the status line and headers, kmalloc'd: http_header() reads them */
    int      stopped;         /* a streamed body that on_data cut short */
} http_response_t;

#define HTTP_GET  0
#define HTTP_POST 1

/* A GET (or a POST of form, application/x-www-form-urlencoded). 0, or -1
 * and r->error says why. At most max bytes of body. */
int  http_request(int method, const char *url, const char *form, http_response_t *r, size_t max, uint64_t timeout_ms);
void http_free(http_response_t *r); /* the body and the head */

/* Any request: a method, headers of the caller's, a body of any type, and
 * the body of the answer kept or streamed.
 *
 * Streaming is for answers that come over minutes - a model writing - or
 * are too big to keep: with on_data set, a 2xx answer's body goes to it as
 * it arrives, chunked coding undone, and r->body stays NULL; an answer that
 * is not a success is kept in r->body as usual, since it says why. While
 * streaming, timeout_ms is how long the server may go silent, not the
 * whole exchange. */
typedef struct {
    const char *method;       /* "GET" if NULL; "POST", "PUT", "PATCH", "DELETE" ... */
    const char *url;
    const char *headers;      /* more request headers, each line ending in "\r\n"; NULL for none */
    const void *body;         /* NULL for none */
    size_t      body_len;
    const char *content_type; /* the body's; NULL: application/x-www-form-urlencoded */
    size_t      max;          /* the most body kept; 0 for 8 MiB */
    uint64_t    timeout_ms;   /* 0 for 20 s */
    int       (*on_data)(void *ctx, const uint8_t *p, size_t n); /* nonzero stops the stream */
    void       *ctx;
    int         no_redirects; /* a 3xx comes back as it is, its Location resolved into r->url */
    /* With on_data: once a 2xx answer's head is in (status line and
     * headers, as text), whether to stream its body (nonzero) or keep it in
     * r->body as if on_data were not set (0). The request then asks for
     * gzip as usual, so a body that comes compressed should be kept. NULL:
     * every 2xx body is streamed, and asked for uncompressed. */
    int       (*on_head)(void *ctx, int status, const char *head);
} http_req_t;

int http_send(const http_req_t *q, http_response_t *r);
/* A header of the answer, the first of that name: 1 if it is there. */
int http_header(const http_response_t *r, const char *name, char *out, size_t cap);
/* The next header of that name after from (NULL: the first) - for
 * Set-Cookie, which comes many times. Returns where it was, to pass as from
 * next time, or NULL when there are no more. */
const char *http_header_next(const http_response_t *r, const char *name, const char *from, char *out, size_t cap);
/* The same as http_header, on a head given as text (on_head's). */
int http_head_field(const char *head, const char *name, char *out, size_t cap);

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
