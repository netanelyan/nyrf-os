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

/* One request, one response; no redirects. */
static int once(int method, const url_t *u, const char *form, http_response_t *r, size_t max, uint64_t timeout_ms)
{
    ip4_t ip;
    int   e = net_resolve(u->host, &ip, timeout_ms < 6000 ? timeout_ms : 6000);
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

    char         req[URL_MAX + 640];
    const size_t flen = form != NULL ? strlen(form) : 0;
    int          n    = ksnprintf(req, sizeof(req),
                                  "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Mozilla/5.0 (nyrf OS; x86_64) nyrf-web/1.0\r\n"
                                  "Accept: text/html,application/xhtml+xml,text/plain;q=0.9,image/png,*/*;q=0.5\r\n"
                                  "Accept-Language: en\r\nAccept-Encoding: gzip\r\nConnection: close\r\n",
                                  method == HTTP_POST ? "POST" : "GET", u->path, u->host);
    if (method == HTTP_POST) {
        n += ksnprintf(req + n, sizeof(req) - (size_t)n,
                       "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %u\r\n", (unsigned)flen);
    }
    n += ksnprintf(req + n, sizeof(req) - (size_t)n, "\r\n");
    if (conn_write(&c, req, (size_t)n) < 0 || (flen > 0 && conn_write(&c, form, flen) < 0)) {
        conn_close(&c);
        fail(r, "the request could not be sent", NULL);
        return -1;
    }

    /* Everything, to the end of the stream or of the body. */
    size_t   cap = 65536, len = 0, head_end = 0;
    uint8_t *buf = kmalloc(cap + 1);
    int64_t  content_length = -1;
    int      chunked = 0;
    const uint64_t until = timer_now_ns() / 1000000 + timeout_ms;
    while (buf != NULL) {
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
            break;
        }
        const int64_t got = conn_read(&c, buf + len, cap - len, until - now);
        if (got <= 0) {
            break;
        }
        len += (size_t)got;
        if (head_end == 0) {
            for (size_t i = 3; i < len; i++) {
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
                buf[head_end - 1] = (uint8_t)saved;
            }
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

int http_request(int method, const char *url, const char *form, http_response_t *r, size_t max, uint64_t timeout_ms)
{
    memset(r, 0, sizeof(*r));
    const uint64_t t0 = timer_now_ns();
    char           at[URL_MAX];
    ksnprintf(at, sizeof(at), "%s", url);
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
        if (once(method, &u, form, r, max, timeout_ms) != 0) {
            ksnprintf(r->url, sizeof(r->url), "%s", current);
            r->ms = (timer_now_ns() - t0) / 1000000;
            return -1;
        }
        if (r->status >= 300 && r->status < 400 && r->url[0] != '\0') {
            char next[URL_MAX];
            if (!url_resolve(current, r->url, next, sizeof(next))) {
                ksnprintf(r->url, sizeof(r->url), "%s", current);
                break;
            }
            kfree(r->body);
            r->body = NULL;
            r->len  = 0;
            ksnprintf(at, sizeof(at), "%s", next);
            if (r->status != 307 && r->status != 308) {
                method = HTTP_GET; /* a POST redirected is a GET, as browsers do it */
                form   = NULL;
            }
            continue;
        }
        ksnprintf(r->url, sizeof(r->url), "%s", current);
        break;
    }
    r->ms = (timer_now_ns() - t0) / 1000000;
    return 0;
}

void http_free(http_response_t *r)
{
    kfree(r->body);
    r->body = NULL;
    r->len  = 0;
}
