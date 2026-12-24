/* The cookie jar. See include/kernel/cookie.h.
 *
 * One array of cookies, in memory, for the whole browser: every tab and
 * every load shares it, the way a session cookie set by a login form has
 * to be there for the next page. Kernel tasks all run on the first CPU, so
 * holding off preemption is the lock; the file is read and written outside
 * it, since reading may sleep.
 *
 * Storing follows RFC 6265's section 5.3 step by step: the name and value
 * up to the first ';', then the attributes; Max-Age over Expires; a Domain
 * must cover the host that set it and not be a public suffix such as
 * co.uk, or the cookie is refused; a cookie with a path, a domain and a
 * name already kept replaces that one, keeping when it was first made.
 * The newer rules browsers added since are kept too: a Secure cookie only
 * from a TLS page, the __Secure- and __Host- prefixes, and no page script
 * touching an HttpOnly cookie.
 *
 * Sending (5.4): every unexpired cookie whose domain and path match, Secure
 * ones only over TLS, longest paths first. There is no list of public
 * suffixes here, only the few second-level ones that matter most; a site,
 * for SameSite, is the last two labels of the host, or three under one of
 * those.
 *
 * The file is one cookie a line, tab-separated, only those with an expiry:
 * session cookies die with the browser, as they should. A page that sets
 * twenty cookies writes the file once, when cookie_flush() is called after
 * the response. */

#include <kernel/cookie.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define COOKIE_FILE  NYSH_HOME "/.config/web/cookies"
#define COOKIES_MAX  1500
#define PER_DOMAIN   80
#define NAMEVAL_MAX  4096
#define DOMAIN_MAX   128
#define PATH_MAX_C   192

enum { SS_NONE, SS_LAX, SS_STRICT };

typedef struct {
    char    *name;   /* kmalloc'd: the name, a 0, the value, a 0 */
    char    *value;  /* into the same block */
    char     domain[DOMAIN_MAX];
    char     path[PATH_MAX_C];
    uint64_t expires; /* unix seconds; 0: for this session only */
    uint64_t created; /* an order, not a time: older cookies first among equals */
    uint64_t used;
    uint8_t  host_only, secure, http_only, samesite;
} cookie_t;

static cookie_t     *jar;
static int           njar, jar_cap;
static uint64_t      seq;
static volatile int  loaded, loading, flushing;
static volatile int  dirty; /* a cookie with an expiry came or went */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int eq_ci(const char *a, size_t n, const char *b)
{
    if (strlen(b) != n) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (lower(a[i]) != lower(b[i])) {
            return 0;
        }
    }
    return 1;
}

static int ws(char c)
{
    return c == ' ' || c == '\t';
}

static uint64_t now(void)
{
    return timer_unix_time();
}

/* -- hosts, domains and sites ------------------------------------------------------------- */

static int is_ip(const char *h)
{
    for (; *h != '\0'; h++) {
        if (!((*h >= '0' && *h <= '9') || *h == '.' || *h == ':' || *h == '[' || *h == ']')) {
            return 0;
        }
    }
    return 1;
}

/* RFC 6265 5.1.3: host is domain, or a name under it (and not an address). */
static int domain_match(const char *host, const char *domain)
{
    const size_t hl = strlen(host), dl = strlen(domain);
    if (hl == dl) {
        return strcmp(host, domain) == 0;
    }
    return hl > dl && host[hl - dl - 1] == '.' && strcmp(host + hl - dl, domain) == 0 && !is_ip(host);
}

/* The second-level names under which anyone may register: a cookie for all
 * of co.uk would reach every company in Britain. Not the whole public
 * suffix list - only the ones that come up. */
static int public_suffix(const char *d)
{
    static const char *const two[] = {
        "co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "com.au", "net.au", "org.au", "co.jp", "ne.jp", "or.jp",
        "co.il", "org.il", "ac.il", "gov.il", "co.nz", "co.za", "com.br", "com.cn", "co.in", "co.kr", "com.tw",
        "github.io", "gitlab.io", "pages.dev", "netlify.app", "vercel.app", "herokuapp.com", "blogspot.com",
        "appspot.com", "cloudfront.net", "workers.dev", "web.app", "firebaseapp.com",
    };
    if (strchr(d, '.') == NULL) {
        return 1; /* com, org, il: a top-level name on its own */
    }
    for (unsigned i = 0; i < sizeof(two) / sizeof(two[0]); i++) {
        if (strcmp(d, two[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* The registrable part of a host, for SameSite: example.com for
 * www.example.com, example.co.uk for a.example.co.uk. */
static const char *site_of(const char *host)
{
    if (is_ip(host)) {
        return host;
    }
    /* Where the last one, two and three labels begin; the whole host if
     * it has fewer. */
    const char *from[3] = { host, host, host };
    int         found   = 0;
    for (const char *p = host + strlen(host); p > host && found < 3; p--) {
        if (p[-1] == '.') {
            from[found++] = p;
        }
    }
    return public_suffix(from[1]) ? from[2] : from[1];
}

static int same_site(const char *host, const char *site_url)
{
    url_t s;
    if (site_url == NULL || !url_parse(site_url, &s)) {
        return 1; /* typed, or a bookmark: the browser asked, not another site */
    }
    return strcmp(site_of(host), site_of(s.host)) == 0;
}

/* -- dates (RFC 6265 5.1.1) --------------------------------------------------------------- */

static int delimiter(char c)
{
    const uint8_t u = (uint8_t)c;
    return u == 0x09 || (u >= 0x20 && u <= 0x2F) || (u >= 0x3B && u <= 0x40) || (u >= 0x5B && u <= 0x60) ||
           (u >= 0x7B && u <= 0x7E);
}

/* Days from 1970-01-01 to y-m-d, by Howard Hinnant's days_from_civil. */
static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* A cookie date into unix seconds: 1, or 0 if it is not one. */
static int parse_date(const char *s, size_t n, uint64_t *out)
{
    static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    int have_time = 0, have_day = 0, have_month = 0, have_year = 0;
    int hh = 0, mm = 0, ss = 0, day = 0, month = 0, year = 0;
    for (size_t i = 0; i < n;) {
        while (i < n && delimiter(s[i])) {
            i++;
        }
        const size_t t0 = i;
        while (i < n && !delimiter(s[i])) {
            i++;
        }
        const char  *t  = s + t0;
        const size_t tl = i - t0;
        if (tl == 0) {
            continue;
        }
        /* A time: h:m:s, one or two digits each. */
        if (!have_time) {
            int v[3] = { 0, 0, 0 }, k = 0, digits = 0, ok = 1;
            for (size_t j = 0; j < tl && ok; j++) {
                if (t[j] >= '0' && t[j] <= '9') {
                    v[k] = v[k] * 10 + (t[j] - '0');
                    ok   = ++digits <= 2;
                } else if (t[j] == ':' && k < 2 && digits > 0) {
                    k++, digits = 0;
                } else {
                    ok = j > 0 && k == 2 && digits > 0; /* digits, then anything */
                    break;
                }
            }
            if (ok && k == 2 && digits > 0) {
                hh = v[0], mm = v[1], ss = v[2], have_time = 1;
                continue;
            }
        }
        int digits = 0, v = 0;
        while ((size_t)digits < tl && t[digits] >= '0' && t[digits] <= '9' && digits < 5) {
            v = v * 10 + (t[digits] - '0');
            digits++;
        }
        if (!have_day && digits >= 1 && digits <= 2) {
            day = v, have_day = 1;
            continue;
        }
        if (!have_month && tl >= 3) {
            for (int m = 0; m < 12; m++) {
                if (lower(t[0]) == months[m * 3] && lower(t[1]) == months[m * 3 + 1] && lower(t[2]) == months[m * 3 + 2]) {
                    month = m + 1, have_month = 1;
                    break;
                }
            }
            if (have_month) {
                continue;
            }
        }
        if (!have_year && digits >= 2 && digits <= 4) {
            year = v, have_year = 1;
            continue;
        }
    }
    if (!have_time || !have_day || !have_month || !have_year) {
        return 0;
    }
    year += year >= 70 && year <= 99 ? 1900 : year <= 69 ? 2000 : 0;
    if (day < 1 || day > 31 || year < 1601 || hh > 23 || mm > 59 || ss > 59) {
        return 0;
    }
    const int64_t t = days_from_civil(year, month, day) * 86400 + hh * 3600 + mm * 60 + ss;
    *out            = t <= 0 ? 1 : (uint64_t)t; /* 0 means "a session"; the past is the past */
    return 1;
}

/* -- the jar ------------------------------------------------------------------------------------ */

static int expired(const cookie_t *c, uint64_t t)
{
    return c->expires != 0 && c->expires <= t;
}

static void drop(int i)
{
    if (jar[i].expires != 0) {
        dirty = 1;
    }
    kfree(jar[i].name);
    jar[i] = jar[--njar];
}

/* Room for one more: what has expired first, then the least used of its
 * domain if that has too many, then the least used of all. Called locked. */
static void make_room(const char *domain)
{
    const uint64_t t = now();
    for (int i = njar - 1; i >= 0; i--) {
        if (expired(&jar[i], t)) {
            drop(i);
        }
    }
    int of_domain = 0, lru_d = -1, lru = -1;
    for (int i = 0; i < njar; i++) {
        if (strcmp(jar[i].domain, domain) == 0) {
            of_domain++;
            lru_d = lru_d < 0 || jar[i].used < jar[lru_d].used ? i : lru_d;
        }
        lru = lru < 0 || jar[i].used < jar[lru].used ? i : lru;
    }
    if (of_domain >= PER_DOMAIN && lru_d >= 0) {
        drop(lru_d);
    } else if (njar >= COOKIES_MAX && lru >= 0) {
        drop(lru);
    }
}

/* Keeps a cookie made outside the lock (its name block is the jar's now),
 * replacing one of the same name, domain and path. Called locked. 0 if it
 * was refused. */
static int keep(cookie_t *c, int from_script, int from_secure)
{
    const uint64_t t = now();
    for (int i = 0; i < njar; i++) {
        cookie_t *o = &jar[i];
        if (strcmp(o->name, c->name) != 0 || strcmp(o->domain, c->domain) != 0) {
            continue;
        }
        /* A page without TLS may not touch a Secure cookie of the same name
         * on a path it covers (draft-ietf-httpbis-cookie-alone). */
        if (!from_secure && o->secure && !c->secure && strncmp(c->path, o->path, strlen(c->path)) == 0) {
            return 0;
        }
        if (strcmp(o->path, c->path) != 0) {
            continue;
        }
        if (o->http_only && from_script) {
            return 0;
        }
        c->created = o->created;
        drop(i);
        break;
    }
    if (expired(c, t)) {
        return 0; /* it was there to delete the old one */
    }
    int same = 0;
    for (int i = 0; i < njar; i++) {
        same += strcmp(jar[i].domain, c->domain) == 0;
    }
    if (same >= PER_DOMAIN || njar >= COOKIES_MAX) {
        make_room(c->domain);
    }
    if (njar == jar_cap) {
        const int cap = jar_cap ? jar_cap * 2 : 64;
        cookie_t *n   = kmalloc(sizeof(cookie_t) * (size_t)cap);
        if (n == NULL) {
            return 0;
        }
        memcpy(n, jar, sizeof(cookie_t) * (size_t)njar);
        kfree(jar);
        jar     = n;
        jar_cap = cap;
    }
    if (c->created == 0) {
        c->created = ++seq;
    }
    c->used     = ++seq;
    jar[njar++] = *c;
    if (c->expires != 0) {
        dirty = 1;
    }
    return 1;
}

static void load(void);

/* The jar read from the file once, before the first use. */
static void ready(void)
{
    if (loaded) {
        return;
    }
    sched_preempt_disable();
    const int mine = !loading;
    loading        = 1;
    sched_preempt_enable();
    if (mine) {
        load();
        loaded = 1;
        return;
    }
    for (int i = 0; i < 2000 && !loaded; i++) {
        sched_yield(); /* another task is reading it */
    }
}

/* -- Set-Cookie ------------------------------------------------------------------------------ */

static void trim(const char **s, const char **e)
{
    while (*s < *e && ws(**s)) {
        (*s)++;
    }
    while (*e > *s && ws((*e)[-1])) {
        (*e)--;
    }
}

static void store(const char *url, const char *set, int from_script)
{
    url_t u;
    if (set == NULL || !url_parse(url, &u)) {
        return;
    }
    const int secure_origin = strcmp(u.scheme, "https") == 0 || strcmp(u.host, "localhost") == 0;
    const char *end = set + strlen(set);
    const char *semi = set;
    while (semi < end && *semi != ';') {
        semi++;
    }
    const char *eq = set;
    while (eq < semi && *eq != '=') {
        eq++;
    }
    if (eq == semi) {
        return; /* no '=': a cookie with no name, which nothing here makes use of */
    }
    const char *ns = set, *ne = eq, *vs = eq + 1, *ve = semi;
    trim(&ns, &ne);
    trim(&vs, &ve);
    const size_t nl = (size_t)(ne - ns), vl = (size_t)(ve - vs);
    if (nl == 0 || nl + vl > NAMEVAL_MAX) {
        return;
    }
    for (const char *p = ns; p < ve; p++) {
        if ((uint8_t)*p < 0x20 || *p == 0x7F) {
            return; /* control characters: refused, as the RFC says */
        }
    }

    cookie_t c;
    memset(&c, 0, sizeof(c));
    c.samesite       = SS_LAX; /* what browsers assume when a site does not say */
    int      have_max = 0, have_exp = 0, have_domain = 0, path_set = 0;
    int64_t  max_age  = 0;
    uint64_t exp      = 0;
    for (const char *a = semi; a < end;) {
        a++;
        const char *ae = a;
        while (ae < end && *ae != ';') {
            ae++;
        }
        const char *k = a, *ke = a;
        while (ke < ae && *ke != '=') {
            ke++;
        }
        const char *v = ke < ae ? ke + 1 : ae, *vend = ae;
        trim(&k, &ke);
        trim(&v, &vend);
        const size_t kl = (size_t)(ke - k), al = (size_t)(vend - v);
        if (eq_ci(k, kl, "expires")) {
            have_exp = parse_date(v, al, &exp);
        } else if (eq_ci(k, kl, "max-age") && al > 0) {
            const char *p   = v;
            const int   neg = *p == '-';
            p += neg;
            int64_t n = 0;
            int     ok = p < vend;
            for (; p < vend; p++) {
                if (*p < '0' || *p > '9') {
                    ok = 0;
                    break;
                }
                n = n < 400LL * 86400 * 365 ? n * 10 + (*p - '0') : n;
            }
            if (ok) {
                max_age  = neg ? -n : n;
                have_max = 1;
            }
        } else if (eq_ci(k, kl, "domain") && al > 0) {
            if (*v == '.') {
                v++;
            }
            size_t o = 0;
            for (; v < vend && o + 1 < sizeof(c.domain); v++) {
                c.domain[o++] = lower(*v);
            }
            c.domain[o] = '\0';
            have_domain = o > 0;
        } else if (eq_ci(k, kl, "path")) {
            if (al > 0 && *v == '/' && al < sizeof(c.path)) {
                memcpy(c.path, v, al);
                c.path[al] = '\0';
                path_set   = 1;
            }
        } else if (eq_ci(k, kl, "secure")) {
            c.secure = 1;
        } else if (eq_ci(k, kl, "httponly")) {
            c.http_only = 1;
        } else if (eq_ci(k, kl, "samesite")) {
            c.samesite = eq_ci(v, al, "strict") ? SS_STRICT : eq_ci(v, al, "none") ? SS_NONE : SS_LAX;
        }
        a = ae;
    }

    /* Where it lives: the host alone, or a domain over it. */
    if (have_domain) {
        if (public_suffix(c.domain)) {
            if (strcmp(c.domain, u.host) != 0) {
                return;
            }
            have_domain = 0; /* a site that is itself a suffix keeps its cookies to itself */
        } else if (!domain_match(u.host, c.domain)) {
            return;
        }
    }
    if (!have_domain) {
        ksnprintf(c.domain, sizeof(c.domain), "%s", u.host);
        c.host_only = 1;
    }
    if (!path_set) {
        /* The default path: the request's, up to its last '/'. */
        char p[URL_MAX];
        ksnprintf(p, sizeof(p), "%s", u.path);
        char *q = strchr(p, '?');
        if (q != NULL) {
            *q = '\0';
        }
        char *slash = strrchr(p, '/');
        if (slash == NULL || slash == p) {
            ksnprintf(c.path, sizeof(c.path), "/");
        } else {
            *slash = '\0';
            ksnprintf(c.path, sizeof(c.path), "%s", p);
        }
    }
    if (c.secure && !secure_origin) {
        return;
    }
    if (c.samesite == SS_NONE && !c.secure) {
        c.samesite = SS_LAX; /* None without Secure is refused as None */
    }
    if (from_script && c.http_only) {
        return;
    }
    if (nl > 9 && strncmp(ns, "__Secure-", 9) == 0 && (!c.secure || !secure_origin)) {
        return;
    }
    if (nl > 7 && strncmp(ns, "__Host-", 7) == 0 &&
        (!c.secure || !secure_origin || !c.host_only || strcmp(c.path, "/") != 0)) {
        return;
    }
    if (have_max) {
        c.expires = max_age <= 0 ? 1 : now() + (uint64_t)max_age;
    } else if (have_exp) {
        c.expires = exp;
    }

    char *block = kmalloc(nl + vl + 2);
    if (block == NULL) {
        return;
    }
    memcpy(block, ns, nl);
    block[nl] = '\0';
    memcpy(block + nl + 1, vs, vl);
    block[nl + 1 + vl] = '\0';
    c.name  = block;
    c.value = block + nl + 1;
    ready();
    sched_preempt_disable();
    const int kept = keep(&c, from_script, secure_origin);
    sched_preempt_enable();
    if (!kept) {
        kfree(block);
    }
}

void cookie_store(const char *url, const char *site, const char *set_cookie)
{
    (void)site; /* a cross-site response may set cookies; SameSite governs only sending */
    store(url, set_cookie, 0);
}

void cookie_set_from_script(const char *url, const char *s)
{
    store(url, s, 1);
}

/* -- Cookie ------------------------------------------------------------------------------------- */

static int path_match(const char *req, const char *cp)
{
    const size_t cl = strlen(cp), rl = strlen(req);
    if (strcmp(req, cp) == 0) {
        return 1;
    }
    return rl > cl && strncmp(req, cp, cl) == 0 && (cp[cl - 1] == '/' || req[cl] == '/');
}

static size_t gather(const char *url, const char *site, int kind, int for_script, char *out, size_t cap)
{
    url_t u;
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!url_parse(url, &u)) {
        return 0;
    }
    char path[URL_MAX];
    ksnprintf(path, sizeof(path), "%s", u.path);
    char *q = strchr(path, '?');
    if (q != NULL) {
        *q = '\0';
    }
    const int      tls  = strcmp(u.scheme, "https") == 0 || strcmp(u.host, "localhost") == 0;
    const int      same = same_site(u.host, site);
    const uint64_t t    = now();
    ready();

    /* The matching ones, by index, longest path first, then the oldest. */
    enum { PICK_MAX = 160 };
    int    pick[PICK_MAX], np = 0;
    size_t o = 0;
    sched_preempt_disable();
    for (int i = 0; i < njar && np < PICK_MAX; i++) {
        const cookie_t *c = &jar[i];
        if (expired(c, t) || (c->secure && !tls) || (for_script && c->http_only)) {
            continue;
        }
        if (c->host_only ? strcmp(u.host, c->domain) != 0 : !domain_match(u.host, c->domain)) {
            continue;
        }
        if (!path_match(path, c->path)) {
            continue;
        }
        if (!same && (c->samesite == SS_STRICT || (c->samesite == SS_LAX && kind != COOKIE_NAVIGATION))) {
            continue;
        }
        int at = np++;
        while (at > 0) {
            const cookie_t *p = &jar[pick[at - 1]];
            const size_t    pl = strlen(p->path), cl = strlen(c->path);
            if (pl > cl || (pl == cl && p->created < c->created)) {
                break;
            }
            pick[at] = pick[at - 1];
            at--;
        }
        pick[at] = i;
    }
    for (int k = 0; k < np; k++) {
        cookie_t    *c   = &jar[pick[k]];
        const size_t nl  = strlen(c->name), vl = strlen(c->value);
        if (o + nl + vl + 4 >= cap) {
            break;
        }
        if (o > 0) {
            out[o++] = ';', out[o++] = ' ';
        }
        memcpy(out + o, c->name, nl), o += nl;
        out[o++] = '=';
        memcpy(out + o, c->value, vl), o += vl;
        c->used = ++seq;
    }
    out[o] = '\0';
    sched_preempt_enable();
    return o;
}

size_t cookie_header(const char *url, const char *site, int kind, char *out, size_t cap)
{
    return gather(url, site, kind, 0, out, cap);
}

size_t cookie_get_for(const char *url, char *out, size_t cap)
{
    return gather(url, url, COOKIE_NAVIGATION, 1, out, cap);
}

/* -- the file ---------------------------------------------------------------------------------- */

static void load(void)
{
    char    *data = NULL;
    uint64_t len  = 0;
    if (vfs_read_file(COOKIE_FILE, NULL, &data, &len) != VFS_OK || data == NULL) {
        return;
    }
    const uint64_t t = now();
    for (char *line = data; line < data + len;) {
        char *e = line;
        while (e < data + len && *e != '\n') {
            e++;
        }
        *e = '\0';
        /* domain host_only path secure http_only samesite expires created name value */
        char *f[10];
        int   nf = 0;
        for (char *p = line; nf < 10;) {
            f[nf++] = p;
            char *tab = nf < 10 ? strchr(p, '\t') : NULL;
            if (tab == NULL) {
                break;
            }
            *tab = '\0';
            p    = tab + 1;
        }
        line = e + 1;
        if (nf != 10 || f[0][0] == '#' || strlen(f[0]) >= DOMAIN_MAX || strlen(f[2]) >= PATH_MAX_C) {
            continue;
        }
        cookie_t c;
        memset(&c, 0, sizeof(c));
        ksnprintf(c.domain, sizeof(c.domain), "%s", f[0]);
        ksnprintf(c.path, sizeof(c.path), "%s", f[2]);
        c.host_only = f[1][0] == '1';
        c.secure    = f[3][0] == '1';
        c.http_only = f[4][0] == '1';
        c.samesite  = (uint8_t)(f[5][0] == '2' ? SS_STRICT : f[5][0] == '0' ? SS_NONE : SS_LAX);
        for (const char *d = f[6]; *d >= '0' && *d <= '9'; d++) {
            c.expires = c.expires * 10 + (uint64_t)(*d - '0');
        }
        for (const char *d = f[7]; *d >= '0' && *d <= '9'; d++) {
            c.created = c.created * 10 + (uint64_t)(*d - '0');
        }
        const size_t nl = strlen(f[8]), vl = strlen(f[9]);
        if (c.expires <= t || nl == 0 || nl + vl > NAMEVAL_MAX) {
            continue;
        }
        char *block = kmalloc(nl + vl + 2);
        if (block == NULL) {
            break;
        }
        memcpy(block, f[8], nl + 1);
        memcpy(block + nl + 1, f[9], vl + 1);
        c.name  = block;
        c.value = block + nl + 1;
        sched_preempt_disable();
        seq = c.created > seq ? c.created : seq;
        if (!keep(&c, 0, 1)) {
            kfree(block);
        }
        sched_preempt_enable();
    }
    kfree(data);
    dirty = 0; /* what was just read is what the file says */
}

void cookie_flush(void)
{
    if (!loaded || !dirty) {
        return;
    }
    sched_preempt_disable();
    if (flushing) {
        sched_preempt_enable();
        return; /* another task is writing; it will see dirty again */
    }
    flushing = 1;
    sched_preempt_enable();
    for (int attempt = 0; attempt < 3; attempt++) {
        sched_preempt_disable();
        size_t need = 64;
        for (int i = 0; i < njar; i++) {
            need += strlen(jar[i].name) + strlen(jar[i].value) + strlen(jar[i].domain) + strlen(jar[i].path) + 64;
        }
        sched_preempt_enable();
        char *buf = kmalloc(need + 4096);
        if (buf == NULL) {
            break;
        }
        const uint64_t t = now();
        sched_preempt_disable();
        size_t o   = (size_t)ksnprintf(buf, need + 4096, "# nyrf Web cookies: domain host-only path secure httponly samesite expires order name value\n");
        int    fit = 1;
        for (int i = 0; i < njar && fit; i++) {
            const cookie_t *c = &jar[i];
            if (c->expires == 0 || expired(c, t)) {
                continue;
            }
            const size_t room = need + 4096 - o;
            const int    n    = ksnprintf(buf + o, room, "%s\t%d\t%s\t%d\t%d\t%d\t%llu\t%llu\t%s\t%s\n", c->domain,
                                          c->host_only, c->path, c->secure, c->http_only, c->samesite,
                                          (unsigned long long)c->expires, (unsigned long long)c->created, c->name,
                                          c->value);
            fit = n > 0 && (size_t)n < room;
            o += fit ? (size_t)n : 0;
        }
        if (fit) {
            dirty = 0;
        }
        sched_preempt_enable();
        if (fit) {
            vfs_mkdir_p(NYSH_HOME "/.config/web", NULL);
            vfs_write_file(COOKIE_FILE, NULL, buf, o, 0);
            kfree(buf);
            break;
        }
        kfree(buf); /* more came while it was being sized: again */
    }
    flushing = 0;
}

/* -- looking and clearing -------------------------------------------------------------------- */

int cookie_count(void)
{
    ready();
    return njar;
}

int cookie_describe(int i, char *out, size_t cap)
{
    ready();
    sched_preempt_disable();
    if (i < 0 || i >= njar) {
        sched_preempt_enable();
        return 0;
    }
    const cookie_t *c = &jar[i];
    ksnprintf(out, cap, "%s%s\t%s\t%s=%.120s\t%s%s%s%s", c->host_only ? "" : ".", c->domain, c->path, c->name,
              c->value, c->expires != 0 ? "kept" : "session", c->secure ? ", Secure" : "",
              c->http_only ? ", HttpOnly" : "",
              c->samesite == SS_STRICT ? ", Strict" : c->samesite == SS_NONE ? ", None" : "");
    sched_preempt_enable();
    return 1;
}

void cookie_clear(const char *host)
{
    ready();
    sched_preempt_disable();
    for (int i = njar - 1; i >= 0; i--) {
        if (host == NULL || domain_match(host, jar[i].domain) || domain_match(jar[i].domain, host)) {
            drop(i);
        }
    }
    dirty = 1;
    sched_preempt_enable();
    cookie_flush();
}
