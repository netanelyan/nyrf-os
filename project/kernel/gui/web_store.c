/* What Web remembers: the pages visited, the bookmarks, each site's zoom,
 * the certificates trusted anyway, and the downloads. See web_priv.h.
 *
 * History is one line a visit in ~/.config/web/history - the time, the
 * address, the title, tab-separated - appended as pages come, and read once
 * into memory when it is first wanted. It keeps the last HISTORY_MAX visits:
 * past that the oldest are let go and the file written afresh. Pages of the
 * browser's own, pictures shown alone and view-source are not visits.
 *
 * Bookmarks stay where they always were, ~/.config/bookmarks (address, a
 * tab, the title), but are kept in memory too: the star in the address bar
 * asks on every frame, and that should not be a read of the disk.
 *
 * The address bar's suggestions come from both. A bookmark beats a visit,
 * an address that begins with what was typed beats one that only contains
 * it, and among equals the one visited more often and more lately wins.
 *
 * A download writes as it comes, in pieces of DL_CHUNK, to a file in
 * ~/Downloads named by the server's Content-Disposition or the address,
 * " (2)" added if the name is taken. Every list here is touched by the
 * loading tasks and the desktop's both; with all kernel tasks on the first
 * CPU, holding off preemption is the lock, and files are read and written
 * outside it. */

#include "web_priv.h"

#include <kernel/fmt.h>
#include <kernel/gui.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#define HISTORY_FILE  NYSH_HOME "/.config/web/history"
#define BOOKMARKS     NYSH_HOME "/.config/bookmarks"
#define ZOOM_FILE     NYSH_HOME "/.config/web/zoom"
#define HISTORY_MAX   3000
#define HISTORY_TRIM  500
#define BOOKMARKS_MAX 400
#define ZOOMS_MAX     200
#define CERTS_MAX     32
#define DOWNLOADS_MAX 24
#define DL_CHUNK      (256 * 1024)

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* Case-blind: where needle is in hay, or -1. */
static int find_ci(const char *hay, const char *needle)
{
    const size_t n = strlen(needle);
    if (n == 0) {
        return 0;
    }
    for (int i = 0; hay[i] != '\0'; i++) {
        size_t k = 0;
        while (k < n && hay[i + k] != '\0' && lower(hay[i + k]) == lower(needle[k])) {
            k++;
        }
        if (k == n) {
            return i;
        }
    }
    return -1;
}

static char *dup(const char *s)
{
    const size_t n = strlen(s);
    char        *d = kmalloc(n + 1);
    if (d != NULL) {
        memcpy(d, s, n + 1);
    }
    return d;
}

/* A title fit for one line of a file: no tabs, no line breaks. */
static void flat(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; s != NULL && *s != '\0' && o + 1 < cap; s++) {
        out[o++] = *s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s;
    }
    out[o] = '\0';
}

static void host_of(const char *url, char *out, size_t cap)
{
    url_t u;
    ksnprintf(out, cap, "%s", url_parse(url, &u) ? u.host : "");
}

/* -- history -------------------------------------------------------------------------------- */

typedef struct {
    uint64_t t;
    char    *url;
    char    *title;
} visit_t;

static visit_t     *visits;
static int          nvisits, visits_cap;
static volatile int history_ready, history_loading;

static int remembered(const char *url)
{
    return strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0 || strncmp(url, "file://", 7) == 0;
}

/* Called locked. */
static void push_visit(uint64_t t, char *url, char *title)
{
    if (nvisits == visits_cap) {
        const int cap = visits_cap ? visits_cap * 2 : 256;
        visit_t  *n   = kmalloc(sizeof(visit_t) * (size_t)cap);
        if (n == NULL) {
            kfree(url);
            kfree(title);
            return;
        }
        memcpy(n, visits, sizeof(visit_t) * (size_t)nvisits);
        kfree(visits);
        visits     = n;
        visits_cap = cap;
    }
    visits[nvisits].t     = t;
    visits[nvisits].url   = url;
    visits[nvisits].title = title;
    nvisits++;
}

static void history_load(void)
{
    if (history_ready) {
        return;
    }
    sched_preempt_disable();
    const int mine  = !history_loading;
    history_loading = 1;
    sched_preempt_enable();
    if (!mine) {
        for (int i = 0; i < 2000 && !history_ready; i++) {
            sched_yield();
        }
        return;
    }
    char    *data = NULL;
    uint64_t len  = 0;
    if (vfs_read_file(HISTORY_FILE, NULL, &data, &len) == VFS_OK && data != NULL) {
        for (char *line = data; line < data + len;) {
            char *e = line;
            while (e < data + len && *e != '\n') {
                e++;
            }
            *e        = '\0';
            char *tab = strchr(line, '\t');
            char *tab2 = tab != NULL ? strchr(tab + 1, '\t') : NULL;
            if (tab2 != NULL) {
                *tab = *tab2 = '\0';
                uint64_t t   = 0;
                for (const char *d = line; *d >= '0' && *d <= '9'; d++) {
                    t = t * 10 + (uint64_t)(*d - '0');
                }
                char *u = dup(tab + 1), *ti = dup(tab2 + 1);
                if (u != NULL && ti != NULL) {
                    sched_preempt_disable();
                    push_visit(t, u, ti);
                    sched_preempt_enable();
                } else {
                    kfree(u);
                    kfree(ti);
                }
            }
            line = e + 1;
        }
    }
    kfree(data);
    history_ready = 1;
}

/* The whole list written afresh: after trimming, or clearing. */
static void history_rewrite(void)
{
    sched_preempt_disable();
    size_t need = 16;
    for (int i = 0; i < nvisits; i++) {
        need += strlen(visits[i].url) + strlen(visits[i].title) + 24;
    }
    sched_preempt_enable();
    char *buf = kmalloc(need + 8192);
    if (buf == NULL) {
        return;
    }
    size_t o = 0;
    sched_preempt_disable();
    for (int i = 0; i < nvisits && o + 2400 < need + 8192; i++) {
        o += (size_t)ksnprintf(buf + o, need + 8192 - o, "%llu\t%s\t%s\n", (unsigned long long)visits[i].t,
                               visits[i].url, visits[i].title);
    }
    sched_preempt_enable();
    vfs_mkdir_p(NYSH_HOME "/.config/web", NULL);
    vfs_write_file(HISTORY_FILE, NULL, buf, o, 0);
    kfree(buf);
}

void web_history_add(const char *url, const char *title)
{
    if (!remembered(url)) {
        return;
    }
    history_load();
    char t[200];
    flat(t, sizeof(t), title);
    const uint64_t now = timer_unix_time();
    /* The same page again straight after: one visit, its title brought up to date. */
    sched_preempt_disable();
    if (nvisits > 0 && strcmp(visits[nvisits - 1].url, url) == 0) {
        char *nt = NULL;
        if (strcmp(visits[nvisits - 1].title, t) != 0) {
            sched_preempt_enable();
            nt = dup(t);
            sched_preempt_disable();
        }
        if (nvisits > 0 && strcmp(visits[nvisits - 1].url, url) == 0) {
            visits[nvisits - 1].t = now;
            if (nt != NULL) {
                kfree(visits[nvisits - 1].title);
                visits[nvisits - 1].title = nt;
            }
            sched_preempt_enable();
            return;
        }
        kfree(nt);
    }
    sched_preempt_enable();
    char *u = dup(url), *ti = dup(t);
    if (u == NULL || ti == NULL) {
        kfree(u);
        kfree(ti);
        return;
    }
    sched_preempt_disable();
    push_visit(now, u, ti);
    int trim = nvisits > HISTORY_MAX;
    if (trim) {
        for (int i = 0; i < HISTORY_TRIM; i++) {
            kfree(visits[i].url);
            kfree(visits[i].title);
        }
        memmove(visits, visits + HISTORY_TRIM, sizeof(visit_t) * (size_t)(nvisits - HISTORY_TRIM));
        nvisits -= HISTORY_TRIM;
    }
    sched_preempt_enable();
    if (trim) {
        history_rewrite();
        return;
    }
    char line[URL_MAX + 256];
    const int n = ksnprintf(line, sizeof(line), "%llu\t%s\t%s\n", (unsigned long long)now, url, t);
    vfs_mkdir_p(NYSH_HOME "/.config/web", NULL);
    vfs_write_file(HISTORY_FILE, NULL, line, (uint64_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1), 1);
}

void web_history_clear(void)
{
    history_load();
    sched_preempt_disable();
    for (int i = 0; i < nvisits; i++) {
        kfree(visits[i].url);
        kfree(visits[i].title);
    }
    nvisits = 0;
    sched_preempt_enable();
    history_rewrite();
}

int web_history_count(void)
{
    history_load();
    return nvisits;
}

int web_history_get(int i, char *url, size_t ucap, char *title, size_t tcap, uint64_t *when)
{
    history_load();
    sched_preempt_disable();
    if (i < 0 || i >= nvisits) {
        sched_preempt_enable();
        return 0;
    }
    const visit_t *v = &visits[nvisits - 1 - i];
    ksnprintf(url, ucap, "%s", v->url);
    ksnprintf(title, tcap, "%s", v->title);
    *when = v->t;
    sched_preempt_enable();
    return 1;
}

/* -- bookmarks -------------------------------------------------------------------------------- */

typedef struct {
    char *url, *title;
} mark_t;

static mark_t marks[BOOKMARKS_MAX];
static int    nmarks, marks_ready;

static void marks_load(void)
{
    if (marks_ready) {
        return;
    }
    marks_ready   = 1;
    char    *data = NULL;
    uint64_t len  = 0;
    if (vfs_read_file(BOOKMARKS, NULL, &data, &len) != VFS_OK || data == NULL) {
        return;
    }
    for (char *line = data; line < data + len && nmarks < BOOKMARKS_MAX;) {
        char *e = line;
        while (e < data + len && *e != '\n') {
            e++;
        }
        *e        = '\0';
        char *tab = strchr(line, '\t');
        if (tab != NULL) {
            *tab = '\0';
            char *u = dup(line), *t = dup(tab[1] != '\0' ? tab + 1 : line);
            if (u != NULL && t != NULL) {
                marks[nmarks].url   = u;
                marks[nmarks].title = t;
                nmarks++;
            } else {
                kfree(u);
                kfree(t);
            }
        }
        line = e + 1;
    }
    kfree(data);
}

static void marks_save(void)
{
    size_t need = 16;
    for (int i = 0; i < nmarks; i++) {
        need += strlen(marks[i].url) + strlen(marks[i].title) + 4;
    }
    char *buf = kmalloc(need);
    if (buf == NULL) {
        return;
    }
    size_t o = 0;
    for (int i = 0; i < nmarks; i++) {
        o += (size_t)ksnprintf(buf + o, need - o, "%s\t%s\n", marks[i].url, marks[i].title);
    }
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(BOOKMARKS, NULL, buf, o, 0);
    kfree(buf);
}

int web_bookmarked(const char *url)
{
    marks_load();
    for (int i = 0; i < nmarks; i++) {
        if (strcmp(marks[i].url, url) == 0) {
            return 1;
        }
    }
    return 0;
}

int web_bookmark_toggle(const char *url, const char *title)
{
    marks_load();
    for (int i = 0; i < nmarks; i++) {
        if (strcmp(marks[i].url, url) == 0) {
            kfree(marks[i].url);
            kfree(marks[i].title);
            memmove(&marks[i], &marks[i + 1], sizeof(mark_t) * (size_t)(nmarks - i - 1));
            nmarks--;
            marks_save();
            return 0;
        }
    }
    if (nmarks == BOOKMARKS_MAX) {
        return 0;
    }
    char t[160];
    flat(t, sizeof(t), title != NULL && title[0] != '\0' ? title : url);
    char *u = dup(url), *ti = dup(t);
    if (u == NULL || ti == NULL) {
        kfree(u);
        kfree(ti);
        return 0;
    }
    marks[nmarks].url   = u;
    marks[nmarks].title = ti;
    nmarks++;
    marks_save();
    return 1;
}

int web_bookmark_count(void)
{
    marks_load();
    return nmarks;
}

int web_bookmark_get(int i, char *url, size_t ucap, char *title, size_t tcap)
{
    marks_load();
    if (i < 0 || i >= nmarks) {
        return 0;
    }
    ksnprintf(url, ucap, "%s", marks[i].url);
    ksnprintf(title, tcap, "%s", marks[i].title);
    return 1;
}

/* -- suggestions ---------------------------------------------------------------------------- */

/* How well a page fits what was typed: 0 not at all. */
static int fits(const char *typed, const char *url, const char *title)
{
    const char *bare = strstr(url, "://");
    bare             = bare != NULL ? bare + 3 : url;
    if (strncmp(bare, "www.", 4) == 0 && strncmp(typed, "www.", 4) != 0) {
        bare += 4;
    }
    if (find_ci(bare, typed) == 0 || find_ci(url, typed) == 0) {
        return 3; /* the start of the address */
    }
    if (find_ci(bare, typed) > 0) {
        return 2;
    }
    if (title != NULL && find_ci(title, typed) >= 0) {
        return 1;
    }
    return 0;
}

int web_suggest(const char *typed, suggestion_t *out, int max)
{
    while (*typed == ' ') {
        typed++;
    }
    if (typed[0] == '\0' || max <= 0) {
        return 0;
    }
    marks_load();
    history_load();
    int n     = 0;
    int score[SUGGEST_MAX * 2];
    max       = max > SUGGEST_MAX ? SUGGEST_MAX : max;
    /* Bookmarks first, then visits, the latest first; each address once.
     * A candidate goes in by its score, the weakest falling off the end. */
    for (int pass = 0; pass < 2; pass++) {
        const int count = pass == 0 ? nmarks : nvisits;
        for (int k = 0; k < count && k < 2000; k++) {
            char url[URL_MAX], title[96];
            if (pass == 0) {
                ksnprintf(url, sizeof(url), "%s", marks[k].url);
                ksnprintf(title, sizeof(title), "%s", marks[k].title);
            } else {
                sched_preempt_disable();
                if (k >= nvisits) {
                    sched_preempt_enable();
                    break;
                }
                ksnprintf(url, sizeof(url), "%s", visits[nvisits - 1 - k].url);
                ksnprintf(title, sizeof(title), "%s", visits[nvisits - 1 - k].title);
                sched_preempt_enable();
            }
            const int f = fits(typed, url, title);
            if (f == 0) {
                continue;
            }
            int dup_at = -1;
            for (int i = 0; i < n && dup_at < 0; i++) {
                dup_at = strcmp(out[i].url, url) == 0 ? i : -1;
            }
            const int s = f * 10 + (pass == 0 ? 5 : 0);
            if (dup_at >= 0) {
                if (score[dup_at] < s) {
                    score[dup_at] = s;
                }
                continue;
            }
            int at = n;
            while (at > 0 && score[at - 1] < s) {
                at--;
            }
            if (at >= max) {
                continue;
            }
            const int last = n < max ? n : max - 1;
            memmove(&out[at + 1], &out[at], sizeof(suggestion_t) * (size_t)(last - at));
            memmove(&score[at + 1], &score[at], sizeof(int) * (size_t)(last - at));
            ksnprintf(out[at].url, sizeof(out[at].url), "%s", url);
            ksnprintf(out[at].title, sizeof(out[at].title), "%s", title);
            out[at].bookmark = pass == 0;
            score[at]        = s;
            n                = n < max ? n + 1 : max;
        }
    }
    return n;
}

/* -- zoom ------------------------------------------------------------------------------------ */

static struct {
    char host[96];
    int  pct;
} zooms[ZOOMS_MAX];
static int nzooms, zooms_ready;

static void zooms_load(void)
{
    if (zooms_ready) {
        return;
    }
    zooms_ready   = 1;
    char    *data = NULL;
    uint64_t len  = 0;
    if (vfs_read_file(ZOOM_FILE, NULL, &data, &len) != VFS_OK || data == NULL) {
        return;
    }
    for (char *line = data; line < data + len && nzooms < ZOOMS_MAX;) {
        char *e = line;
        while (e < data + len && *e != '\n') {
            e++;
        }
        *e        = '\0';
        char *tab = strchr(line, '\t');
        if (tab == NULL) {
            tab = strchr(line, ' '); /* written by hand, perhaps */
        }
        if (tab != NULL) {
            *tab  = '\0';
            int v = 0;
            for (const char *d = tab + 1; *d >= '0' && *d <= '9'; d++) {
                v = v * 10 + (*d - '0');
            }
            if (v >= 30 && v <= 300) {
                ksnprintf(zooms[nzooms].host, sizeof(zooms[nzooms].host), "%s", line);
                zooms[nzooms].pct = v;
                nzooms++;
            }
        }
        line = e + 1;
    }
    kfree(data);
}

int web_zoom_of(const char *url)
{
    char host[96];
    host_of(url, host, sizeof(host));
    zooms_load();
    for (int i = 0; i < nzooms; i++) {
        if (strcmp(zooms[i].host, host) == 0) {
            return zooms[i].pct;
        }
    }
    return 100;
}

void web_zoom_keep(const char *url, int percent)
{
    char host[96];
    host_of(url, host, sizeof(host));
    if (host[0] == '\0') {
        return;
    }
    zooms_load();
    int i = 0;
    while (i < nzooms && strcmp(zooms[i].host, host) != 0) {
        i++;
    }
    if (percent == 100) {
        if (i < nzooms) {
            zooms[i] = zooms[--nzooms];
        }
    } else if (i < nzooms) {
        zooms[i].pct = percent;
    } else if (nzooms < ZOOMS_MAX) {
        ksnprintf(zooms[nzooms].host, sizeof(zooms[nzooms].host), "%s", host);
        zooms[nzooms++].pct = percent;
    }
    char   buf[ZOOMS_MAX * 104];
    size_t o = 0;
    for (int k = 0; k < nzooms; k++) {
        o += (size_t)ksnprintf(buf + o, sizeof(buf) - o, "%s\t%d\n", zooms[k].host, zooms[k].pct);
    }
    vfs_mkdir_p(NYSH_HOME "/.config/web", NULL);
    vfs_write_file(ZOOM_FILE, NULL, buf, o, 0);
}

/* -- certificates trusted anyway ------------------------------------------------------------- */

static char certs[CERTS_MAX][128];
static int  ncerts;

void web_cert_allow(const char *host)
{
    if (!web_cert_allowed(host) && ncerts < CERTS_MAX) {
        ksnprintf(certs[ncerts++], sizeof(certs[0]), "%s", host);
    }
}

int web_cert_allowed(const char *host)
{
    for (int i = 0; i < ncerts; i++) {
        if (strcmp(certs[i], host) == 0) {
            return 1;
        }
    }
    return 0;
}

/* -- downloads -------------------------------------------------------------------------------- */

static download_t *downloads[DOWNLOADS_MAX];
static int         ndownloads;

/* The file's name: Content-Disposition's filename, or the address's last part. */
static void name_for(const char *url, const char *head, char *out, size_t cap)
{
    char cd[512];
    out[0] = '\0';
    if (head != NULL && http_head_field(head, "content-disposition", cd, sizeof(cd))) {
        const char *f = strstr(cd, "filename*=");
        if (f != NULL) {
            f += 10;
            const char *q = strstr(f, "''");
            f             = q != NULL ? q + 2 : f;
        } else if ((f = strstr(cd, "filename=")) != NULL) {
            f += 9;
        }
        if (f != NULL) {
            const int quoted = *f == '"';
            f += quoted;
            size_t o = 0;
            for (; *f != '\0' && o + 1 < cap && (quoted ? *f != '"' : *f != ';' && *f != ' '); f++) {
                if (*f == '%' && f[1] != '\0' && f[2] != '\0') {
                    const char h[3] = { f[1], f[2], 0 };
                    int        v    = 0, ok = 1;
                    for (int k = 0; k < 2; k++) {
                        const char c = h[k];
                        const int  d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                       : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                        ok = ok && d >= 0, v = v * 16 + d;
                    }
                    if (ok) {
                        out[o++] = (char)v;
                        f += 2;
                        continue;
                    }
                }
                out[o++] = *f;
            }
            out[o] = '\0';
        }
    }
    if (out[0] == '\0') {
        char path[URL_MAX];
        ksnprintf(path, sizeof(path), "%s", url);
        char *q = strchr(path, '?');
        if (q != NULL) {
            *q = '\0';
        }
        q = strchr(path, '#');
        if (q != NULL) {
            *q = '\0';
        }
        const char *slash = strrchr(path, '/');
        size_t      o     = 0;
        for (const char *s = slash != NULL ? slash + 1 : path; *s != '\0' && o + 1 < cap; s++) {
            if (*s == '%' && s[1] == '2' && s[2] == '0') {
                out[o++] = ' ';
                s += 2;
            } else {
                out[o++] = *s;
            }
        }
        out[o] = '\0';
    }
    /* Nothing that would leave the folder, or that FAT cannot hold. */
    for (char *c = out; *c != '\0'; c++) {
        if (*c == '/' || *c == '\\' || *c == ':' || *c == '*' || *c == '?' || *c == '"' || *c == '<' ||
            *c == '>' || *c == '|' || (uint8_t)*c < 0x20) {
            *c = '_';
        }
    }
    if (out[0] == '\0' || strcmp(out, ".") == 0 || strcmp(out, "..") == 0) {
        ksnprintf(out, cap, "download");
    }
    if (strlen(out) > 60) {
        out[60] = '\0'; /* a name FAT's long names hold comfortably */
    }
}

download_t *web_download_begin(const char *url, const char *head, const char *type)
{
    download_t *d = kzalloc(sizeof(download_t));
    if (d == NULL) {
        return NULL;
    }
    (void)type;
    char name[72];
    name_for(url, head, name, sizeof(name));
    vfs_mkdir_p(NYSH_HOME "/Downloads", NULL);
    /* A name not yet taken: "name (2).ext" if it is. */
    for (int k = 1; k < 100; k++) {
        if (k == 1) {
            ksnprintf(d->name, sizeof(d->name), "%s", name);
        } else {
            const char *dot = strrchr(name, '.');
            const int   at  = dot != NULL && dot != name ? (int)(dot - name) : (int)strlen(name);
            ksnprintf(d->name, sizeof(d->name), "%.*s (%d)%s", at, name, k, name + at);
        }
        ksnprintf(d->path, sizeof(d->path), "%s/Downloads/%s", NYSH_HOME, d->name);
        vfs_node_t *n;
        if (vfs_lookup(d->path, NULL, &n) != VFS_OK) {
            break;
        }
    }
    ksnprintf(d->url, sizeof(d->url), "%s", url);
    char v[32];
    if (head != NULL && http_head_field(head, "content-length", v, sizeof(v))) {
        for (const char *c = v; *c >= '0' && *c <= '9'; c++) {
            d->total = d->total * 10 + (uint64_t)(*c - '0');
        }
    }
    d->t0 = timer_now_ns() / 1000000;
    if (vfs_create(d->path, NULL, VFS_FILE, &d->file) != VFS_OK) {
        d->file = NULL;
    }
    d->buf = kmalloc(DL_CHUNK);
    if (d->file == NULL || d->buf == NULL) {
        d->state = DL_FAILED;
        ksnprintf(d->why, sizeof(d->why), "could not make %s", d->path);
    }
    sched_preempt_disable();
    if (ndownloads == DOWNLOADS_MAX) {
        download_t *old = downloads[0];
        if (old->state != DL_RUNNING) {
            memmove(&downloads[0], &downloads[1], sizeof(downloads[0]) * (DOWNLOADS_MAX - 1));
            ndownloads--;
            kfree(old->buf);
            kfree(old);
        }
    }
    if (ndownloads < DOWNLOADS_MAX) {
        downloads[ndownloads++] = d;
    }
    sched_preempt_enable();
    return d;
}

static int flush_chunk(download_t *d)
{
    if (d->nbuf == 0) {
        return 0;
    }
    const int64_t w = vfs_write(d->file, d->got - d->nbuf, d->buf, d->nbuf);
    if (w != (int64_t)d->nbuf) {
        ksnprintf(d->why, sizeof(d->why), "the disk is full, or would not write");
        return -1;
    }
    d->nbuf = 0;
    return 0;
}

int web_download_write(download_t *d, const uint8_t *p, size_t n)
{
    if (d == NULL || d->state != DL_RUNNING) {
        return 1;
    }
    if (d->stop) {
        return 1;
    }
    while (n > 0) {
        const size_t take = DL_CHUNK - d->nbuf < n ? DL_CHUNK - d->nbuf : n;
        memcpy(d->buf + d->nbuf, p, take);
        d->nbuf += take;
        d->got += take;
        p += take;
        n -= take;
        if (d->nbuf == DL_CHUNK && flush_chunk(d) != 0) {
            d->state = DL_FAILED;
            return 1;
        }
    }
    return 0;
}

void web_download_end(download_t *d, int ok, const char *why)
{
    if (d == NULL) {
        return;
    }
    if (d->state == DL_RUNNING) {
        if (flush_chunk(d) != 0) {
            ok = 0;
            why = d->why;
        }
        d->state = d->stop ? DL_STOPPED : ok ? DL_DONE : DL_FAILED;
        if (!ok && why != NULL && why != d->why) {
            ksnprintf(d->why, sizeof(d->why), "%s", why);
        }
    }
    d->t1 = timer_now_ns() / 1000000;
    kfree(d->buf);
    d->buf = NULL;
    char body[200];
    if (d->state == DL_DONE) {
        ksnprintf(body, sizeof(body), "%s, %llu KB, is in ~/Downloads.", d->name, (unsigned long long)(d->got / 1024));
        gui_request(GUI_REQ_NOTIFY, 0, "Downloaded", body);
    } else if (d->state == DL_FAILED) {
        ksnprintf(body, sizeof(body), "%s: %s", d->name, d->why);
        gui_request(GUI_REQ_NOTIFY, 0, "Download failed", body);
    }
}

typedef struct {
    char        url[URL_MAX];
    char        site[URL_MAX];
    download_t *d;
    int         status;
} dl_job_t;

static int job_head(void *ctx, int status, const char *head)
{
    dl_job_t *j = ctx;
    j->status   = status;
    char enc[32];
    if (http_head_field(head, "content-encoding", enc, sizeof(enc)) && strncmp(enc, "gzip", 4) == 0) {
        return 0; /* kept, so it is undone before it is written */
    }
    j->d = web_download_begin(j->url, head, NULL);
    return j->d != NULL;
}

static int job_data(void *ctx, const uint8_t *p, size_t n)
{
    dl_job_t *j = ctx;
    return web_download_write(j->d, p, n);
}

static void job_main(void *arg)
{
    dl_job_t       *j = arg;
    http_response_t r;
    const fetch_req_t q = {
        .url        = j->url,
        .site       = j->site[0] != '\0' ? j->site : NULL,
        .navigation = 1,
        .max        = 64u << 20,
        .timeout_ms = 30000,
        .on_head    = job_head,
        .on_data    = job_data,
        .ctx        = j,
    };
    const int e = web_fetch(&q, &r);
    if (j->d == NULL && e == 0 && r.status == 200 && r.body != NULL) {
        /* Kept whole - compressed, or a data: or file: address: written now. */
        j->d = web_download_begin(r.url, r.head, r.type);
        web_download_write(j->d, r.body, r.len);
    }
    if (j->d != NULL) {
        web_download_end(j->d, e == 0 && (r.status == 200 || r.status == 0 || j->status == 200), r.error[0] != '\0' ? r.error : "the server refused");
    } else {
        char body[200];
        ksnprintf(body, sizeof(body), "%s", e != 0 ? r.error : "the server refused it");
        gui_request(GUI_REQ_NOTIFY, 0, "Download failed", body);
    }
    http_free(&r);
    kfree(j);
    sched_exit();
}

void web_download_start(const char *url, const char *site)
{
    dl_job_t *j = kzalloc(sizeof(dl_job_t));
    if (j == NULL) {
        return;
    }
    ksnprintf(j->url, sizeof(j->url), "%s", url);
    ksnprintf(j->site, sizeof(j->site), "%s", site != NULL ? site : "");
    if (sched_create("web-dl", job_main, j, SCHED_PRIO_SHELL) < 0) {
        kfree(j);
    }
}

int web_download_count(void)
{
    return ndownloads;
}

download_t *web_download_get(int i)
{
    sched_preempt_disable();
    download_t *d = i >= 0 && i < ndownloads ? downloads[ndownloads - 1 - i] : NULL;
    sched_preempt_enable();
    return d;
}
