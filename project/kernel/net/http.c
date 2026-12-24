/* HTTP/1.1 and URLs. See include/kernel/http.h. */

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/net.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/x509.h>
#include <kernel/zlib.h>

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int prefix_ci(const char *s, const char *p)
{
    for (; *p != '\0'; s++, p++) {
        if (lower(*s) != lower(*p)) {
            return 0;
        }
    }
    return 1;
}

/* -- URLs --------------------------------------------------------------------------------- */

int url_parse(const char *s, url_t *u)
{
    memset(u, 0, sizeof(*u));
    if (prefix_ci(s, "https://")) {
        ksnprintf(u->scheme, sizeof(u->scheme), "https");
        u->port = 443;
        s += 8;
    } else if (prefix_ci(s, "http://")) {
        ksnprintf(u->scheme, sizeof(u->scheme), "http");
        u->port = 80;
        s += 7;
    } else {
        return 0;
    }
    size_t h = 0;
    while (*s != '\0' && *s != '/' && *s != ':' && *s != '?' && *s != '#') {
        if (h + 1 >= sizeof(u->host)) {
            return 0;
        }
        u->host[h++] = lower(*s++);
    }
    u->host[h] = '\0';
    if (h == 0) {
        return 0;
    }
    if (*s == ':') {
        uint32_t port = 0;
        for (s++; *s >= '0' && *s <= '9'; s++) {
            port = port * 10 + (uint32_t)(*s - '0');
        }
        if (port == 0 || port > 65535) {
            return 0;
        }
        u->port = (uint16_t)port;
    }
    size_t p = 0;
    if (*s != '/') {
        u->path[p++] = '/';
    }
    for (; *s != '\0' && *s != '#' && p + 4 < sizeof(u->path); s++) {
        /* Spaces and what is not ASCII, as a server expects them: escaped. */
        const uint8_t c = (uint8_t)*s;
        if (c <= ' ' || c >= 0x7F) {
            static const char hex[] = "0123456789ABCDEF";
            u->path[p++] = '%';
            u->path[p++] = hex[c >> 4];
            u->path[p++] = hex[c & 15];
        } else {
            u->path[p++] = (char)c;
        }
    }
    u->path[p] = '\0';
    return 1;
}

void url_format(const url_t *u, char *out, size_t cap)
{
    const int def = (strcmp(u->scheme, "https") == 0 && u->port == 443) || (strcmp(u->scheme, "http") == 0 && u->port == 80);
    if (def) {
        ksnprintf(out, cap, "%s://%s%s", u->scheme, u->host, u->path);
    } else {
        ksnprintf(out, cap, "%s://%s:%u%s", u->scheme, u->host, (unsigned)u->port, u->path);
    }
}

/* "." and ".." out of a path, in place. */
static void normalize(char *path)
{
    char  *q = strchr(path, '?');
    char   query[URL_MAX] = "";
    if (q != NULL) {
        ksnprintf(query, sizeof(query), "%s", q);
        *q = '\0';
    }
    char   out[URL_MAX];
    size_t n = 0;
    out[0]   = '\0';
    for (char *seg = path; *seg != '\0';) {
        while (*seg == '/') {
            seg++;
        }
        char *end = seg;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        const size_t len   = (size_t)(end - seg);
        const int    slash = *end == '/';
        if (len == 1 && seg[0] == '.') {
            /* nothing */
        } else if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            while (n > 0 && out[n - 1] != '/') {
                n--;
            }
            if (n > 0) {
                n--;
            }
        } else if (len > 0 && n + len + 2 < sizeof(out)) {
            out[n++] = '/';
            memcpy(out + n, seg, len);
            n += len;
        }
        const int dots = (len == 1 && seg[0] == '.') || (len == 2 && seg[0] == '.' && seg[1] == '.');
        if (*end == '\0' && (slash || len == 0 || dots) && n + 1 < sizeof(out)) {
            out[n++] = '/'; /* a trailing slash stays */
        }
        seg = end;
    }
    if (n == 0) {
        out[n++] = '/';
    }
    out[n] = '\0';
    ksnprintf(path, URL_MAX, "%s%s", out, query);
}

int url_resolve(const char *base, const char *ref, char *out, size_t cap)
{
    while (*ref == ' ' || *ref == '\t' || *ref == '\n' || *ref == '\r') {
        ref++;
    }
    url_t b;
    if (prefix_ci(ref, "http://") || prefix_ci(ref, "https://")) {
        if (!url_parse(ref, &b)) {
            return 0;
        }
        url_format(&b, out, cap);
        return 1;
    }
    for (const char *c = ref; *c != '\0' && *c != '/' && *c != '?' && *c != '#'; c++) {
        if (*c == ':') {
            return 0; /* another scheme: mailto:, javascript:, data: */
        }
    }
    if (!url_parse(base, &b)) {
        return 0;
    }
    if (ref[0] == '/' && ref[1] == '/') {
        char full[URL_MAX + 16];
        ksnprintf(full, sizeof(full), "%s:%s", b.scheme, ref);
        return url_resolve(base, full, out, cap);
    }
    char path[URL_MAX];
    if (ref[0] == '\0' || ref[0] == '#') {
        ksnprintf(path, sizeof(path), "%s", b.path);
    } else if (ref[0] == '/') {
        ksnprintf(path, sizeof(path), "%s", ref);
    } else if (ref[0] == '?') {
        char *q = strchr(b.path, '?');
        if (q != NULL) {
            *q = '\0';
        }
        ksnprintf(path, sizeof(path), "%s%s", b.path, ref);
    } else {
        char *q = strchr(b.path, '?');
        if (q != NULL) {
            *q = '\0';
        }
        char *slash = strrchr(b.path, '/');
        if (slash != NULL) {
            slash[1] = '\0';
        }
        ksnprintf(path, sizeof(path), "%s%s", b.path, ref);
    }
    char *hash = strchr(path, '#');
    if (hash != NULL) {
        *hash = '\0';
    }
    normalize(path);
    url_t r = b;
    ksnprintf(r.path, sizeof(r.path), "%s", path);
    url_format(&r, out, cap);
    return 1;
}

/* -- a connection: TCP, or TLS over it ------------------------------------------------------- */

typedef struct {
    int    sock;
    tls_t *tls;
} conn_t;

static int64_t conn_write(conn_t *c, const void *p, size_t n)
{
    return c->tls != NULL ? tls_write(c->tls, p, n) : tcp_send(c->sock, p, n);
}

static int64_t conn_read(conn_t *c, void *p, size_t n, uint64_t timeout_ms)
{
    return c->tls != NULL ? tls_read(c->tls, p, n, timeout_ms) : tcp_recv(c->sock, p, n, timeout_ms);
}

static void conn_close(conn_t *c)
{
    if (c->tls != NULL) {
        tls_close(c->tls);
    }
    if (c->sock >= 0) {
        tcp_close(c->sock);
    }
}

/* -- the response ----------------------------------------------------------------------------- */

/* The value of a header in the head, into out: 1 if it is there. */
static int header(const char *head, const char *name, char *out, size_t cap)
{
    const size_t n = strlen(name);
    for (const char *line = strchr(head, '\n'); line != NULL; line = strchr(line, '\n')) {
        line++;
        if (prefix_ci(line, name) && line[n] == ':') {
            const char *v = line + n + 1;
            while (*v == ' ' || *v == '\t') {
                v++;
            }
            size_t k = 0;
            while (v[k] != '\0' && v[k] != '\r' && v[k] != '\n' && k + 1 < cap) {
                out[k] = v[k];
                k++;
            }
            out[k] = '\0';
            return 1;
        }
    }
    return 0;
}

static int64_t hexnum(const uint8_t *p, size_t n, size_t *used)
{
    int64_t v = 0;
    size_t  i = 0;
    for (; i < n; i++) {
        const uint8_t c = p[i];
        const int     d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) {
            break;
        }
        v = v * 16 + d;
        if (v > (1 << 30)) {
            return -1;
        }
    }
    *used = i;
    return i == 0 ? -1 : v;
}

/* Chunked transfer coding, undone in place: the body's length, or -1. */
static int64_t unchunk(uint8_t *b, size_t n)
{
    size_t in = 0, out = 0;
    for (;;) {
        size_t        used;
        const int64_t size = hexnum(b + in, n - in, &used);
        if (size < 0) {
            return out > 0 ? (int64_t)out : -1; /* cut short: what there is */
        }
        in += used;
        while (in < n && b[in] != '\n') {
            in++; /* chunk extensions */
        }
        in++;
        if (size == 0) {
            return (int64_t)out;
        }
        const size_t take = (size_t)size < n - in ? (size_t)size : (in < n ? n - in : 0);
        memmove(b + out, b + in, take);
        out += take;
        in += take;
        if (take < (size_t)size) {
            return (int64_t)out;
        }
        in += 2; /* the CRLF after the chunk */
        if (in >= n) {
            return (int64_t)out;
        }
    }
}

static void fail(http_response_t *r, const char *why, const char *detail)
{
    ksnprintf(r->error, sizeof(r->error), "%s%s%s", why, detail != NULL ? ": " : "", detail != NULL ? detail : "");
}

/* -- streaming: a body handed on as it comes ------------------------------------------------
 *
 * A streamed body cannot be undone in place, as unchunk() does, because it
 * never is all in one place: a chunk's size line can end in one read and
 * its data begin in the next. So chunked coding is undone byte by byte,
 * by a machine that remembers where in a chunk it is. */

enum { DC_SIZE, DC_EXT, DC_DATA, DC_AFTER, DC_DONE };

typedef struct {
    int      state;
    uint64_t left;   /* data still due in this chunk; while reading its size, the size so far */
    int      digits;
} dechunk_t;

/* Feeds n bytes; the data in them goes to q->on_data. 1 when the body is
 * complete, -1 when on_data asked to stop or the coding is broken, else 0. */
static int dechunk(dechunk_t *d, const uint8_t *p, size_t n, const http_req_t *q)
{
    size_t i = 0;
    while (i < n) {
        const uint8_t c = p[i];
        switch (d->state) {
        case DC_SIZE: {
            const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (v >= 0) {
                if (d->left > (1u << 30)) {
                    return -1;
                }
                d->left = d->left * 16 + (uint64_t)v;
                d->digits++;
            } else if (c == '\n') {
                if (d->digits == 0) {
                    return -1;
                }
                d->state = d->left == 0 ? DC_DONE : DC_DATA;
            } else if (c != '\r') {
                d->state = DC_EXT; /* ";name=value", or spaces */
            }
            i++;
            break;
        }
        case DC_EXT:
            if (c == '\n') {
                if (d->digits == 0) {
                    return -1;
                }
                d->state = d->left == 0 ? DC_DONE : DC_DATA;
            }
            i++;
            break;
        case DC_DATA: {
            const size_t take = d->left < n - i ? (size_t)d->left : n - i;
            if (q->on_data(q->ctx, p + i, take) != 0) {
                return -1;
            }
            i += take;
            d->left -= take;
            if (d->left == 0) {
                d->state = DC_AFTER;
            }
            break;
        }
        case DC_AFTER: /* the CRLF that ends a chunk's data */
            if (c == '\n') {
                d->state  = DC_SIZE;
                d->left   = 0;
                d->digits = 0;
            }
            i++;
            break;
        default: /* trailers, if any, are of no interest */
            return 1;
        }
    }
    return d->state == DC_DONE ? 1 : 0;
}

/* n bytes of a streamed body, passed on - de-chunked, or up to its
 * Content-Length: 1 when the body is complete or the caller stopped it. */
static int pass_on(const http_req_t *q, http_response_t *r, dechunk_t *dc, int chunked, int64_t content_length,
                   uint64_t *passed, const uint8_t *p, size_t n)
{
    if (n == 0) {
        return 0;
    }
    if (chunked) {
        const int k = dechunk(dc, p, n, q);
        r->stopped  = k < 0;
        return k != 0;
    }
    const size_t give = content_length >= 0 && (int64_t)(*passed + n) > content_length
                            ? (size_t)(content_length - (int64_t)*passed) : n;
    *passed += give;
    r->stopped = give > 0 && q->on_data(q->ctx, p, give) != 0;
    return r->stopped || (content_length >= 0 && (int64_t)*passed >= content_length);
}

/* Whether extra, the caller's headers, already says name - so a default
 * of ours is not sent beside it. */
static int has_header(const char *extra, const char *name)
{
    if (extra == NULL) {
        return 0;
    }
    const size_t n = strlen(name);
    for (const char *line = extra; *line != '\0';) {
        if (prefix_ci(line, name) && line[n] == ':') {
            return 1;
        }
        const char *nl = strchr(line, '\n');
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
    return 0;
}

/* One request, one response; no redirects. */
static int once(const http_req_t *q, const char *method, const url_t *u, const void *body, size_t body_len,
                http_response_t *r)
{
    const uint64_t timeout_ms = q->timeout_ms != 0 ? q->timeout_ms : 20000;
    const size_t   max        = q->max != 0 ? q->max : 8u << 20;
    ip4_t          ip;
    int            e = net_resolve(u->host, &ip, timeout_ms < 6000 ? timeout_ms : 6000);
    if (e != 0) {
        fail(r, u->host, net_strerror(e));
        return -1;
    }
    conn_t c = { .sock = tcp_connect(ip, u->port, 8000), .tls = NULL };
    if (c.sock < 0) {
        fail(r, u->host, net_strerror(c.sock));
        return -1;
    }
    r->secure   = strcmp(u->scheme, "https") == 0;
    r->verified = 0;
    if (r->secure) {
        char err[96];
        c.tls = tls_connect(c.sock, u->host, err, sizeof(err), 10000);
        if (c.tls == NULL) {
            tcp_close(c.sock);
            fail(r, "TLS", err);
            return -1;
        }
        r->verified = tls_verified(c.tls);
        ksnprintf(r->trust, sizeof(r->trust), "%s", r->verified ? "verified" : x509_why());
    }

    /* A streamed body is asked for as it is: gzip would have to be undone
     * as it comes, and the streams this is for are small pieces of text. */
    const int    stream   = q->on_data != NULL;
    const int    has_body = body != NULL || strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 ||
                         strcmp(method, "PATCH") == 0;
    const size_t extra    = q->headers != NULL ? strlen(q->headers) : 0;
    const size_t reqcap   = strlen(u->path) + strlen(u->host) + extra + 768;
    char        *req      = kmalloc(reqcap);
    if (req == NULL) {
        conn_close(&c);
        fail(r, "out of memory", NULL);
        return -1;
    }
    /* The port too when it is not the scheme's own (RFC 7230, 5.4): a
     * server that builds links from Host would otherwise lose it. */
    const int odd_port = u->port != (strcmp(u->scheme, "https") == 0 ? 443 : 80);
    char      port[8]  = "";
    if (odd_port) {
        ksnprintf(port, sizeof(port), ":%u", (unsigned)u->port);
    }
    int n = ksnprintf(req, reqcap, "%s %s HTTP/1.1\r\nHost: %s%s\r\n", method, u->path, u->host, port);
    if (!has_header(q->headers, "user-agent")) {
        n += ksnprintf(req + n, reqcap - (size_t)n, "User-Agent: Mozilla/5.0 (nyrf OS; x86_64) nyrf-web/1.0\r\n");
    }
    if (!has_header(q->headers, "accept")) {
        n += ksnprintf(req + n, reqcap - (size_t)n,
                       "Accept: text/html,application/xhtml+xml,text/plain;q=0.9,image/png,*/*;q=0.5\r\n");
    }
    if (!has_header(q->headers, "accept-language")) {
        n += ksnprintf(req + n, reqcap - (size_t)n, "Accept-Language: en\r\n");
    }
    n += ksnprintf(req + n, reqcap - (size_t)n, "Accept-Encoding: %s\r\nConnection: close\r\n",
                   stream && q->on_head == NULL ? "identity" : "gzip");
    if (has_body) {
        n += ksnprintf(req + n, reqcap - (size_t)n, "Content-Type: %s\r\nContent-Length: %u\r\n",
                       q->content_type != NULL ? q->content_type : "application/x-www-form-urlencoded",
                       (unsigned)body_len);
    }
    if (extra > 0) {
        memcpy(req + n, q->headers, extra);
        n += (int)extra;
    }
    n += ksnprintf(req + n, reqcap - (size_t)n, "\r\n");
    const int sent = conn_write(&c, req, (size_t)n) >= 0 && (body_len == 0 || conn_write(&c, body, body_len) >= 0);
    kfree(req);
    if (!sent) {
        conn_close(&c);
        fail(r, "the request could not be sent", NULL);
        return -1;
    }

    /* Everything, to the end of the stream or of the body - or, streaming,
     * the head, and then the body passed on as it comes. */
    size_t    cap = 65536, len = 0, head_end = 0;
    uint8_t  *buf = kmalloc(cap + 1);
    int64_t   content_length = -1;
    int       chunked = 0, streaming = 0, done = 0;
    uint64_t  passed = 0; /* streamed body bytes, against Content-Length */
    dechunk_t dc     = { 0 };
    uint64_t  until  = timer_now_ns() / 1000000 + timeout_ms;
    while (buf != NULL && !done) {
        if (len == cap) {
            if (cap >= max + 65536) {
                break;
            }
            uint8_t *b = kmalloc(cap * 2 + 1);
            if (b == NULL) {
                break;
            }
            memcpy(b, buf, len);
            kfree(buf);
            buf = b;
            cap *= 2;
        }
        const uint64_t now = timer_now_ns() / 1000000;
        if (now >= until) {
            if (streaming) {
                fail(r, "the server stopped sending", NULL);
            }
            break;
        }
        const size_t  at  = len;
        const int64_t got = conn_read(&c, buf + len, cap - len, until - now);
        if (got <= 0) {
            break;
        }
        len += (size_t)got;
        if (streaming) {
            until = timer_now_ns() / 1000000 + timeout_ms; /* a stream may be long: only silence ends it */
        }
        if (head_end == 0) {
            for (size_t i = at > 3 ? at - 3 : 3; i < len; i++) {
                if (buf[i] == '\n' && buf[i - 1] == '\r' && buf[i - 2] == '\n' && buf[i - 3] == '\r') {
                    head_end = i + 1;
                    break;
                }
            }
            if (head_end != 0) {
                const char saved = (char)buf[head_end - 1];
                buf[head_end - 1] = '\0';
                char v[64];
                if (header((char *)buf, "content-length", v, sizeof(v))) {
                    content_length = 0;
                    for (const char *d = v; *d >= '0' && *d <= '9'; d++) {
                        content_length = content_length * 10 + (*d - '0');
                    }
                }
                chunked = header((char *)buf, "transfer-encoding", v, sizeof(v)) && prefix_ci(v, "chunked");
                int status = 0;
                for (const char *d = (char *)buf + 9; len > 9 && *d >= '0' && *d <= '9'; d++) {
                    status = status * 10 + (*d - '0');
                }
                /* Only a success is streamed: an error's body is a few
                 * hundred bytes that say why, and is kept for the caller.
                 * The caller may keep a success too, having seen its head. */
                const int wanted = stream && status >= 200 && status < 300 &&
                                   (q->on_head == NULL || q->on_head(q->ctx, status, (const char *)buf) != 0);
                buf[head_end - 1] = (uint8_t)saved;
                if (wanted) {
                    streaming = 1;
                    r->status = status;
                    until     = timer_now_ns() / 1000000 + timeout_ms;
                }
            }
            if (streaming) {
                done = pass_on(q, r, &dc, chunked, content_length, &passed, buf + head_end, len - head_end);
                len  = head_end; /* the next read lands where this one's body was */
                continue;
            }
        } else if (streaming) {
            done = pass_on(q, r, &dc, chunked, content_length, &passed, buf + at, len - at);
            len  = at;
            continue;
        }
        if (head_end != 0 && content_length >= 0 && len >= head_end + (size_t)content_length) {
            break;
        }
        if (head_end != 0 && chunked && len >= head_end + 5 && memcmp(buf + len - 5, "0\r\n\r\n", 5) == 0) {
            break;
        }
    }
    conn_close(&c);
    if (buf == NULL || head_end == 0) {
        kfree(buf);
        fail(r, len == 0 ? "the server sent nothing" : "the server's answer is not HTTP", NULL);
        return -1;
    }
    buf[head_end - 1] = '\0';
    const char *head = (const char *)buf;
    if (!prefix_ci(head, "HTTP/1.")) {
        kfree(buf);
        fail(r, "the server's answer is not HTTP", NULL);
        return -1;
    }
    r->head = kmalloc(head_end);
    if (r->head != NULL) {
        memcpy(r->head, head, head_end);
    }
    r->status = 0;
    for (const char *d = head + 9; *d >= '0' && *d <= '9'; d++) {
        r->status = r->status * 10 + (*d - '0');
    }
    char v[URL_MAX];
    if (header(head, "content-type", v, sizeof(v))) {
        size_t k = 0;
        for (; v[k] != '\0' && v[k] != ';' && v[k] != ' ' && k + 1 < sizeof(r->type); k++) {
            r->type[k] = lower(v[k]);
        }
        r->type[k] = '\0';
    }
    if (r->status >= 300 && r->status < 400 && header(head, "location", v, sizeof(v))) {
        ksnprintf(r->url, sizeof(r->url), "%s", v); /* the caller resolves it */
    }
    if (streaming) {
        kfree(buf);
        r->body = NULL;
        r->len  = (size_t)passed;
        return 0;
    }
    const int gzip = header(head, "content-encoding", v, sizeof(v)) && prefix_ci(v, "gzip");

    size_t blen = len - head_end;
    memmove(buf, buf + head_end, blen);
    if (chunked) {
        const int64_t m = unchunk(buf, blen);
        blen            = m > 0 ? (size_t)m : 0;
    } else if (content_length >= 0 && (size_t)content_length < blen) {
        blen = (size_t)content_length;
    }
    if (gzip && blen > 0) {
        uint8_t      *plain = NULL;
        const int64_t m     = zlib_inflate(ZLIB_GZIP, buf, blen, &plain, max);
        kfree(buf);
        if (m < 0) {
            fail(r, "the page's compressed body is damaged", NULL);
            return -1;
        }
        buf  = plain;
        blen = (size_t)m;
        uint8_t *b = kmalloc(blen + 1); /* room for the 0 at the end */
        if (b == NULL) {
            kfree(buf);
            fail(r, "out of memory", NULL);
            return -1;
        }
        memcpy(b, buf, blen);
        kfree(buf);
        buf = b;
    }
    buf[blen] = '\0';
    r->body   = buf;
    r->len    = blen;
    return 0;
}

int http_send(const http_req_t *q, http_response_t *r)
{
    memset(r, 0, sizeof(*r));
    const uint64_t t0     = timer_now_ns();
    const char    *method = q->method != NULL ? q->method : "GET";
    const void    *body   = q->body;
    size_t         blen   = q->body_len;
    char           m[8];
    char           at[URL_MAX];
    ksnprintf(m, sizeof(m), "%s", method);
    ksnprintf(at, sizeof(at), "%s", q->url);
    for (int hop = 0; hop < 8; hop++) {
        url_t u;
        if (!url_parse(at, &u)) {
            fail(r, "not an http or https address", at);
            return -1;
        }
        url_format(&u, r->url, sizeof(r->url));
        char current[URL_MAX];
        ksnprintf(current, sizeof(current), "%s", r->url);
        r->status = 0;
        r->url[0] = '\0';
        if (once(q, m, &u, body, blen, r) != 0) {
            ksnprintf(r->url, sizeof(r->url), "%s", current);
            r->ms = (timer_now_ns() - t0) / 1000000;
            return -1;
        }
        if (!q->no_redirects && r->status >= 300 && r->status < 400 && r->url[0] != '\0') {
            char next[URL_MAX];
            if (!url_resolve(current, r->url, next, sizeof(next))) {
                ksnprintf(r->url, sizeof(r->url), "%s", current);
                break;
            }
            http_free(r);
            ksnprintf(at, sizeof(at), "%s", next);
            if (r->status != 307 && r->status != 308) {
                ksnprintf(m, sizeof(m), "GET"); /* a POST redirected is a GET, as browsers do it */
                body = NULL;
                blen = 0;
            }
            continue;
        }
        if (r->status < 300 || r->status >= 400 || q->no_redirects == 0) {
            ksnprintf(r->url, sizeof(r->url), "%s", current);
        } else {
            /* Not followed: r->url keeps the Location, resolved, for the caller. */
            char next[URL_MAX];
            if (url_resolve(current, r->url, next, sizeof(next))) {
                ksnprintf(r->url, sizeof(r->url), "%s", next);
            }
        }
        break;
    }
    r->ms = (timer_now_ns() - t0) / 1000000;
    return 0;
}

int http_request(int method, const char *url, const char *form, http_response_t *r, size_t max, uint64_t timeout_ms)
{
    const http_req_t q = {
        .method     = method == HTTP_POST ? "POST" : "GET",
        .url        = url,
        .body       = form,
        .body_len   = form != NULL ? strlen(form) : 0,
        .max        = max,
        .timeout_ms = timeout_ms,
    };
    return http_send(&q, r);
}

int http_header(const http_response_t *r, const char *name, char *out, size_t cap)
{
    return r->head != NULL && header(r->head, name, out, cap);
}

int http_head_field(const char *head, const char *name, char *out, size_t cap)
{
    return head != NULL && header(head, name, out, cap);
}

const char *http_header_next(const http_response_t *r, const char *name, const char *from, char *out, size_t cap)
{
    if (r->head == NULL) {
        return NULL;
    }
    const size_t n = strlen(name);
    for (const char *line = strchr(from != NULL ? from : r->head, '\n'); line != NULL; line = strchr(line, '\n')) {
        line++;
        if (prefix_ci(line, name) && line[n] == ':') {
            const char *v = line + n + 1;
            while (*v == ' ' || *v == '\t') {
                v++;
            }
            size_t k = 0;
            while (v[k] != '\0' && v[k] != '\r' && v[k] != '\n' && k + 1 < cap) {
                out[k] = v[k];
                k++;
            }
            out[k] = '\0';
            return line;
        }
    }
    return NULL;
}

void http_free(http_response_t *r)
{
    kfree(r->body);
    kfree(r->head);
    r->body = NULL;
    r->head = NULL;
    r->len  = 0;
}
