/* Fetching, for the browser. See include/kernel/web.h.
 *
 * Every request Web makes comes through web_fetch(): the page, its style
 * sheets, its pictures, a form sent. It is http_send() with what a browser
 * adds around it:
 *
 *   - cookies, from the jar (cookie.c) and back into it, on every hop of a
 *     redirect - which is why redirects are followed here and not in
 *     http.c: a login form answers with a 302 that sets the session cookie,
 *     and the page it points to must be asked for with that cookie;
 *   - the Referer a browser sends by default (the whole address within a
 *     site, only its origin to another, nothing from TLS to plain HTTP), and
 *     Origin on a form sent, which many sites check against forged requests;
 *   - file:// addresses, read from the file system, folders as a list;
 *   - data: addresses, base64 or percent-escaped, for the small pictures
 *     pages put inline;
 *   - a cache of this session's pictures and style sheets, by address, so
 *     going back to a page or opening another of the same site does not
 *     fetch its logo and its sheets again. It holds at most CACHE_BYTES,
 *     the least recently used going first, and never what said no-store.
 *
 * A redirect that turns a POST into a GET drops the body, as browsers do
 * for 301, 302 and 303; 307 and 308 keep both. */

#include <kernel/cookie.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/net.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/web.h>

#define HOPS_MAX    10
#define CACHE_BYTES (24u << 20)
#define CACHE_ONE   (4u << 20)
#define CACHE_MAX   256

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

/* -- addresses ----------------------------------------------------------------------------- */

/* "." and ".." out of an absolute file path, in place. */
static void clean_path(char *path)
{
    char   out[URL_MAX];
    size_t n = 0;
    for (char *seg = path; *seg != '\0';) {
        while (*seg == '/') {
            seg++;
        }
        char *end = seg;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        const size_t len = (size_t)(end - seg);
        if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            while (n > 0 && out[n - 1] != '/') {
                n--;
            }
            n = n > 0 ? n - 1 : 0;
        } else if (len > 0 && !(len == 1 && seg[0] == '.') && n + len + 2 < sizeof(out)) {
            out[n++] = '/';
            memcpy(out + n, seg, len);
            n += len;
        }
        if (*end == '\0' && end > path && end[-1] == '/' && n + 1 < sizeof(out)) {
            out[n++] = '/';
        }
        seg = end;
    }
    if (n == 0) {
        out[n++] = '/';
    }
    out[n] = '\0';
    ksnprintf(path, URL_MAX, "%s", out);
}

int web_resolve(const char *base, const char *ref, char *out, size_t cap)
{
    while (*ref == ' ' || *ref == '\t' || *ref == '\n' || *ref == '\r') {
        ref++;
    }
    if (prefix_ci(ref, "about:") || prefix_ci(ref, "data:") || prefix_ci(ref, "view-source:")) {
        ksnprintf(out, cap, "%s", ref);
        return 1;
    }
    if (prefix_ci(ref, "file:")) {
        char path[URL_MAX];
        const char *p = ref + 5;
        while (*p == '/' && p[1] == '/') {
            p++;
        }
        ksnprintf(path, sizeof(path), "%s", p);
        clean_path(path);
        ksnprintf(out, cap, "file://%s", path);
        return 1;
    }
    if (prefix_ci(base, "view-source:")) {
        return web_resolve(base + 12, ref, out, cap);
    }
    if (prefix_ci(base, "file://") && !prefix_ci(ref, "http://") && !prefix_ci(ref, "https://")) {
        for (const char *c = ref; *c != '\0' && *c != '/' && *c != '?' && *c != '#'; c++) {
            if (*c == ':') {
                return 0; /* mailto: and the like */
            }
        }
        char path[URL_MAX];
        if (ref[0] == '/') {
            ksnprintf(path, sizeof(path), "%s", ref);
        } else if (ref[0] == '#' || ref[0] == '\0') {
            ksnprintf(path, sizeof(path), "%s", base + 7);
        } else {
            ksnprintf(path, sizeof(path), "%s", base + 7);
            char *slash = strrchr(path, '/');
            if (slash != NULL) {
                slash[1] = '\0';
            }
            const size_t l = strlen(path);
            ksnprintf(path + l, sizeof(path) - l, "%s", ref);
        }
        for (char *c = path; *c != '\0'; c++) {
            if (*c == '#' || *c == '?') {
                *c = '\0';
                break;
            }
        }
        clean_path(path);
        ksnprintf(out, cap, "file://%s", path);
        return 1;
    }
    if (prefix_ci(base, "about:")) {
        if (ref[0] == '?') {
            char b[URL_MAX];
            ksnprintf(b, sizeof(b), "%s", base);
            char *q = strchr(b, '?');
            if (q != NULL) {
                *q = '\0';
            }
            ksnprintf(out, cap, "%s%s", b, ref);
            return 1;
        }
        if (prefix_ci(ref, "http://") || prefix_ci(ref, "https://")) {
            return url_resolve(base, ref, out, cap);
        }
        return 0;
    }
    return url_resolve(base, ref, out, cap);
}

/* scheme://host[:port], for Origin and a Referer to another site. */
static void origin_of(const char *url, char *out, size_t cap)
{
    url_t u;
    if (!url_parse(url, &u)) {
        out[0] = '\0';
        return;
    }
    ksnprintf(u.path, sizeof(u.path), "%s", "");
    url_format(&u, out, cap);
}

static int same_origin(const char *a, const char *b)
{
    char oa[URL_MAX], ob[URL_MAX];
    origin_of(a, oa, sizeof(oa));
    origin_of(b, ob, sizeof(ob));
    return oa[0] != '\0' && strcmp(oa, ob) == 0;
}

/* -- file: and data: --------------------------------------------------------------------------- */

static const char *type_by_name(const char *name)
{
    static const struct {
        const char *ext, *type;
    } t[] = {
        { ".html", "text/html" }, { ".htm", "text/html" }, { ".xhtml", "application/xhtml+xml" },
        { ".css", "text/css" }, { ".txt", "text/plain" }, { ".md", "text/plain" }, { ".c", "text/plain" },
        { ".h", "text/plain" }, { ".py", "text/plain" }, { ".sh", "text/plain" }, { ".json", "text/plain" },
        { ".log", "text/plain" }, { ".conf", "text/plain" }, { ".png", "image/png" }, { ".jpg", "image/jpeg" },
        { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" }, { ".webp", "image/webp" },
        { ".svg", "image/svg+xml" }, { ".ico", "image/x-icon" }, { ".bmp", "image/bmp" },
    };
    const char *dot = strrchr(name, '.');
    if (dot == NULL || strchr(dot, '/') != NULL) {
        return "text/plain";
    }
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if (prefix_ci(dot, t[i].ext) && strlen(dot) == strlen(t[i].ext)) {
            return t[i].type;
        }
    }
    return "application/octet-stream";
}

static uint8_t *dup_body(const char *s, size_t n)
{
    uint8_t *b = kmalloc(n + 1);
    if (b != NULL) {
        memcpy(b, s, n);
        b[n] = 0;
    }
    return b;
}

static void escape_html(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; *s != '\0' && o + 6 < cap; s++) {
        if (*s == '<') {
            memcpy(out + o, "&lt;", 4), o += 4;
        } else if (*s == '&') {
            memcpy(out + o, "&amp;", 5), o += 5;
        } else if (*s == '"') {
            memcpy(out + o, "&quot;", 6), o += 6;
        } else {
            out[o++] = *s;
        }
    }
    out[o] = '\0';
}

/* A folder, as a page of its files. */
static int folder_page(const char *path, vfs_node_t *dir, http_response_t *r)
{
    const size_t cap = 256 * 1024;
    char        *h   = kmalloc(cap);
    if (h == NULL) {
        return -1;
    }
    char ep[URL_MAX * 2];
    escape_html(ep, sizeof(ep), path);
    size_t o = (size_t)ksnprintf(h, cap,
                                 "<!doctype html><html><head><title>%s</title><style>"
                                 "body{margin:0;background:#f3f4f8}.w{max-width:760px;margin:0 auto;padding:40px 24px}"
                                 "h1{font-size:24px}a{text-decoration:none}li{margin:4px 0}"
                                 "</style></head><body><div class=w><h1>%s</h1><ul>",
                                 ep, ep);
    const int at_root = strcmp(path, "/") == 0;
    if (!at_root) {
        o += (size_t)ksnprintf(h + o, cap - o, "<li><a href=\"..\">..</a></li>");
    }
    vfs_dirent_t d;
    for (uint64_t i = 0; vfs_readdir(dir, i, &d) == VFS_OK && o + 2400 < cap && i < 4000; i++) {
        char en[600];
        escape_html(en, sizeof(en), d.name);
        const int is_dir = d.type == VFS_DIR;
        o += (size_t)ksnprintf(h + o, cap - o, "<li><a href=\"%s%s%s\">%s%s</a></li>", path,
                               path[strlen(path) - 1] == '/' ? "" : "/", en, en, is_dir ? "/" : "");
    }
    o += (size_t)ksnprintf(h + o, cap - o, "</ul></div></body></html>");
    r->body   = (uint8_t *)h;
    r->len    = o;
    r->status = 200;
    ksnprintf(r->type, sizeof(r->type), "text/html");
    return 0;
}

static int fetch_file(const char *url, http_response_t *r)
{
    char path[URL_MAX];
    ksnprintf(path, sizeof(path), "%s", url + 7);
    /* %20 and the like, as a file's name has them. */
    size_t o = 0;
    for (size_t i = 0; path[i] != '\0'; i++) {
        if (path[i] == '%' && path[i + 1] != '\0' && path[i + 2] != '\0') {
            const char hx[3] = { path[i + 1], path[i + 2], 0 };
            int        v     = 0, ok = 1;
            for (int k = 0; k < 2; k++) {
                const char c = hx[k];
                const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                               : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                ok = ok && d >= 0;
                v  = v * 16 + d;
            }
            if (ok) {
                path[o++] = (char)v;
                i += 2;
                continue;
            }
        }
        path[o++] = path[i];
    }
    path[o] = '\0';
    ksnprintf(r->url, sizeof(r->url), "%s", url);
    vfs_node_t *n;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        ksnprintf(r->error, sizeof(r->error), "%s: no such file or folder", path);
        return -1;
    }
    if (n->type == VFS_DIR) {
        return folder_page(path, n, r);
    }
    char    *data = NULL;
    uint64_t len  = 0;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        ksnprintf(r->error, sizeof(r->error), "%s: could not be read", path);
        return -1;
    }
    r->body = dup_body(data, (size_t)len);
    kfree(data);
    if (r->body == NULL) {
        ksnprintf(r->error, sizeof(r->error), "out of memory");
        return -1;
    }
    r->len    = (size_t)len;
    r->status = 200;
    ksnprintf(r->type, sizeof(r->type), "%s", type_by_name(path));
    return 0;
}

static int b64(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
           : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

static int hexd(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int fetch_data(const char *url, http_response_t *r)
{
    const char *comma = strchr(url, ',');
    if (comma == NULL) {
        ksnprintf(r->error, sizeof(r->error), "a data: address with no data");
        return -1;
    }
    const char *meta = url + 5;
    size_t      k    = 0;
    for (const char *p = meta; p < comma && *p != ';' && k + 1 < sizeof(r->type); p++) {
        r->type[k++] = lower(*p);
    }
    r->type[k]     = '\0';
    const int base64 = comma - meta >= 7 && prefix_ci(comma - 7, ";base64");
    if (k == 0) {
        ksnprintf(r->type, sizeof(r->type), "text/plain");
    }
    const char  *s = comma + 1;
    const size_t n = strlen(s);
    uint8_t     *b = kmalloc(n + 1);
    if (b == NULL) {
        return -1;
    }
    size_t o = 0;
    if (base64) {
        uint32_t acc = 0;
        int      bits = 0;
        for (size_t i = 0; i < n; i++) {
            char c = s[i];
            if (c == '%' && i + 2 < n && hexd(s[i + 1]) >= 0 && hexd(s[i + 2]) >= 0) {
                c = (char)(hexd(s[i + 1]) * 16 + hexd(s[i + 2]));
                i += 2;
            }
            const int v = b64(c);
            if (v < 0) {
                continue; /* '=', spaces, line breaks */
            }
            acc = acc << 6 | (uint32_t)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                b[o++] = (uint8_t)(acc >> bits);
            }
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            if (s[i] == '%' && i + 2 < n && hexd(s[i + 1]) >= 0 && hexd(s[i + 2]) >= 0) {
                b[o++] = (uint8_t)(hexd(s[i + 1]) * 16 + hexd(s[i + 2]));
                i += 2;
            } else {
                b[o++] = (uint8_t)s[i];
            }
        }
    }
    b[o]      = 0;
    r->body   = b;
    r->len    = o;
    r->status = 200;
    ksnprintf(r->url, sizeof(r->url), "%.60s", url);
    return 0;
}

/* -- the cache ---------------------------------------------------------------------------------- */

typedef struct {
    char    *url;
    uint8_t *body;
    size_t   len;
    char     type[64];
    uint64_t used;
} entry_t;

static entry_t  cache[CACHE_MAX];
static int      ncache;
static size_t   cache_bytes;
static uint64_t cache_seq;

static int cache_get(const char *url, http_response_t *r)
{
    int hit = 0;
    sched_preempt_disable();
    for (int i = 0; i < ncache && !hit; i++) {
        if (strcmp(cache[i].url, url) == 0) {
            uint8_t *b = kmalloc(cache[i].len + 1);
            if (b != NULL) {
                memcpy(b, cache[i].body, cache[i].len);
                b[cache[i].len] = 0;
                r->body         = b;
                r->len          = cache[i].len;
                r->status       = 200;
                ksnprintf(r->type, sizeof(r->type), "%s", cache[i].type);
                ksnprintf(r->url, sizeof(r->url), "%s", url);
                cache[i].used = ++cache_seq;
                hit           = 1;
            }
        }
    }
    sched_preempt_enable();
    return hit;
}

static void cache_drop(int i)
{
    kfree(cache[i].url);
    kfree(cache[i].body);
    cache_bytes -= cache[i].len;
    cache[i] = cache[--ncache];
}

static void cache_put(const char *url, const http_response_t *r)
{
    if (r->body == NULL || r->len == 0 || r->len > CACHE_ONE) {
        return;
    }
    char cc[128];
    if (http_header(r, "cache-control", cc, sizeof(cc)) && strstr(cc, "no-store") != NULL) {
        return;
    }
    char    *u = kmalloc(strlen(url) + 1);
    uint8_t *b = kmalloc(r->len);
    if (u == NULL || b == NULL) {
        kfree(u);
        kfree(b);
        return;
    }
    memcpy(u, url, strlen(url) + 1);
    memcpy(b, r->body, r->len);
    sched_preempt_disable();
    for (int i = 0; i < ncache; i++) {
        if (strcmp(cache[i].url, url) == 0) {
            cache_drop(i);
            break;
        }
    }
    while (ncache > 0 && (ncache == CACHE_MAX || cache_bytes + r->len > CACHE_BYTES)) {
        int lru = 0;
        for (int i = 1; i < ncache; i++) {
            lru = cache[i].used < cache[lru].used ? i : lru;
        }
        cache_drop(lru);
    }
    entry_t *e = &cache[ncache++];
    e->url     = u;
    e->body    = b;
    e->len     = r->len;
    e->used    = ++cache_seq;
    ksnprintf(e->type, sizeof(e->type), "%s", r->type);
    cache_bytes += r->len;
    sched_preempt_enable();
}

void web_cache_keep(const char *url, const http_response_t *r)
{
    cache_put(url, r);
}

void web_cache_clear(void)
{
    sched_preempt_disable();
    while (ncache > 0) {
        cache_drop(ncache - 1);
    }
    sched_preempt_enable();
}

size_t web_cache_bytes(void)
{
    return cache_bytes;
}

/* -- requests ------------------------------------------------------------------------------------ */

typedef struct {
    const web_req_t *q;
    http_response_t *r;
} head_ctx_t;

static int pass_head(void *ctx, int status, const char *head)
{
    head_ctx_t *h = ctx;
    return h->q->on_head(h->q->ctx, status, head);
}

static int pass_data(void *ctx, const uint8_t *p, size_t n)
{
    head_ctx_t *h = ctx;
    return h->q->on_data(h->q->ctx, p, n);
}

int web_fetch(const web_req_t *q, http_response_t *r)
{
    memset(r, 0, sizeof(*r));
    if (prefix_ci(q->url, "file:")) {
        return fetch_file(q->url, r);
    }
    if (prefix_ci(q->url, "data:")) {
        return fetch_data(q->url, r);
    }
    const int cacheable = q->cache && q->method == NULL && q->body == NULL && q->on_data == NULL;
    if (cacheable && cache_get(q->url, r)) {
        return 0;
    }

    /* Opened just after the computer started: the network may still be
     * asking for an address, and a page should wait for it, not fail. */
    net_wait_up(8000);
    const uint64_t t0 = timer_now_ns();
    char           at[URL_MAX];
    char           method[8];
    const void    *body = q->body;
    size_t         blen = q->body_len;
    ksnprintf(at, sizeof(at), "%s", q->url);
    ksnprintf(method, sizeof(method), "%s", q->method != NULL ? q->method : "GET");
    char *headers = kmalloc(12288);
    char *set     = kmalloc(4400);
    if (headers == NULL || set == NULL) {
        kfree(headers);
        kfree(set);
        ksnprintf(r->error, sizeof(r->error), "out of memory");
        return -1;
    }
    head_ctx_t hc = { q, r };
    int        result = -1;
    for (int hop = 0; hop < HOPS_MAX; hop++) {
        /* What a browser says about itself and where it came from. */
        size_t o = 0;
        o += (size_t)ksnprintf(headers + o, 12288 - o, "Accept: %s\r\n",
                               q->accept != NULL ? q->accept
                               : q->navigation   ? "text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.8"
                                                 : "*/*");
        if (q->site != NULL && q->site[0] != '\0' && strncmp(q->site, "about:", 6) != 0 &&
            strncmp(q->site, "file:", 5) != 0) {
            const int downgrade = prefix_ci(q->site, "https:") && prefix_ci(at, "http:");
            if (!downgrade) {
                char ref[URL_MAX];
                if (same_origin(q->site, at)) {
                    ksnprintf(ref, sizeof(ref), "%s", q->site);
                } else {
                    origin_of(q->site, ref, sizeof(ref) - 1);
                    const size_t l = strlen(ref);
                    ksnprintf(ref + l, sizeof(ref) - l, "/");
                }
                o += (size_t)ksnprintf(headers + o, 12288 - o, "Referer: %s\r\n", ref);
            }
            if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
                char org[URL_MAX];
                origin_of(q->site, org, sizeof(org));
                o += (size_t)ksnprintf(headers + o, 12288 - o, "Origin: %s\r\n", org);
            }
        }
        char *cookies = kmalloc(8192);
        if (cookies != NULL) {
            if (cookie_header(at, q->site, q->navigation ? COOKIE_NAVIGATION : COOKIE_SUBRESOURCE, cookies, 8192) > 0 &&
                o + strlen(cookies) + 16 < 12288) {
                o += (size_t)ksnprintf(headers + o, 12288 - o, "Cookie: %s\r\n", cookies);
            }
            kfree(cookies);
        }
        if (q->headers != NULL && o + strlen(q->headers) + 1 < 12288) {
            o += (size_t)ksnprintf(headers + o, 12288 - o, "%s", q->headers);
        }
        if (q->hop != NULL) {
            ksnprintf(q->hop, URL_MAX, "%s", at);
        }
        const http_req_t hq = {
            .method       = method,
            .url          = at,
            .headers      = headers,
            .body         = body,
            .body_len     = blen,
            .content_type = q->content_type,
            .max          = q->max,
            .timeout_ms   = q->timeout_ms,
            .on_data      = q->on_data != NULL ? pass_data : NULL,
            .on_head      = q->on_head != NULL ? pass_head : NULL,
            .ctx          = &hc,
            .no_redirects = 1,
        };
        if (http_send(&hq, r) != 0) {
            break;
        }
        /* What it set, kept before anything else is asked. */
        const char *from = NULL;
        while ((from = http_header_next(r, "set-cookie", from, set, 4400)) != NULL) {
            cookie_store(at, q->site, set);
        }
        result = 0;
        if (r->status >= 300 && r->status < 400 && r->status != 304 && strcmp(r->url, at) != 0 && r->url[0] != '\0') {
            if (hop + 1 == HOPS_MAX) {
                break; /* too many: the last answer, as it is */
            }
            ksnprintf(at, sizeof(at), "%s", r->url);
            if (r->status != 307 && r->status != 308) {
                ksnprintf(method, sizeof(method), "GET");
                body = NULL;
                blen = 0;
            }
            http_free(r);
            memset(r, 0, sizeof(*r));
            result = -1;
            continue;
        }
        break;
    }
    kfree(headers);
    kfree(set);
    cookie_flush();
    r->ms = (timer_now_ns() - t0) / 1000000;
    if (result == 0 && cacheable && r->status == 200) {
        cache_put(q->url, r);
    }
    return result;
}
