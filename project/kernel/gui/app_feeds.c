/* Feeds: news from the sites you follow, newest first, in one list.
 *
 * A feed is an address that answers with RSS 2.0, RSS 1.0 (RDF) or Atom;
 * the list of them is ~/.config/feeds, a line each, with a few to start
 * from. A task of its own fetches each over HTTP or HTTPS and reads it
 * where it lies: every <item> or <entry>, its title, its link (Atom's
 * href), its date (RFC 822 or ISO 8601, as seconds since 1970 so feeds
 * mix), and a line of its summary - CDATA kept, HTML taken out, entities
 * resolved. A click opens the story in Web; read ones fade. They are
 * fetched again every half hour while the window is open, and with R. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/web.h>

#define FEEDS_FILE NYSH_HOME "/.config/feeds"
#define FEEDS_MAX  24
#define ITEMS_MAX  600
#define PER_FEED   60
#define SIDE_W     230
#define HEAD_H     58
#define ROW_H      76
#define REFRESH_MS (30 * 60 * 1000)

typedef struct {
    char url[400];
    char title[80];
    int  state; /* 0 not yet, 1 read, 2 failed */
    char error[80];
    int  count;
} feed_t;

typedef struct {
    int      feed;
    uint64_t when; /* seconds since 1970, UTC; 0 if none was given */
    char     title[160];
    char     link[400];
    char     summary[240];
} story_t;

typedef struct {
    volatile int done, orphan;
    int          nfeeds;
    feed_t       feeds[FEEDS_MAX];
    int          nitems;
    story_t       items[ITEMS_MAX];
} job_t;

typedef struct {
    int      nfeeds;
    feed_t   feeds[FEEDS_MAX];
    int      nitems;
    story_t  *items;
    job_t   *job;
    int      view; /* -1 every feed, or one */
    int      sel, scroll, hover, hover_feed, hover_x;
    char     field[400];
    int      flen, typing;
    uint64_t fetched_ms;
    /* Links opened, by a hash of each: they fade. */
    uint32_t read[256];
    int      nread;
} feeds_t;

static feeds_t *F(const window_t *w)
{
    return (feeds_t *)w->priv;
}

static const char *const starters[] = {
    "https://news.ycombinator.com/rss", "https://lobste.rs/rss", "https://feeds.npr.org/1001/rss.xml",
    "https://www.kernel.org/feeds/kdist.xml", "https://xkcd.com/atom.xml",
};

/* -- reading a feed where it lies -------------------------------------------------------- */

static int name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':' || c == '-' || c == '_';
}

/* The next <name ...> in [p, end): where its '<' is, or NULL. */
static const char *tag(const char *p, const char *end, const char *name)
{
    const size_t n = strlen(name);
    for (; p + n + 1 < end; p++) {
        if (p[0] == '<' && memcmp(p + 1, name, n) == 0 && !name_char(p[1 + n])) {
            return p;
        }
    }
    return NULL;
}

/* An element's inside: from after its '>' to its </name>. 0 if there is none. */
static int inside(const char *p, const char *end, const char *name, const char **in, const char **in_end)
{
    const char *t = tag(p, end, name);
    if (t == NULL) {
        return 0;
    }
    const char *gt = memchr(t, '>', (size_t)(end - t));
    if (gt == NULL) {
        return 0;
    }
    if (gt[-1] == '/') { /* <name/>: empty */
        *in = *in_end = gt + 1;
        return 1;
    }
    char         close[40];
    const int    cl = ksnprintf(close, sizeof(close), "</%s", name);
    const char *c  = gt + 1;
    for (; c + cl <= end; c++) {
        if (memcmp(c, close, (size_t)cl) == 0) {
            break;
        }
    }
    if (c + cl > end) {
        return 0;
    }
    *in = gt + 1, *in_end = c;
    return 1;
}

/* An attribute's value in a tag starting at t. */
static int attr(const char *t, const char *end, const char *name, char *out, size_t cap)
{
    const char  *gt = memchr(t, '>', (size_t)(end - t));
    const size_t n  = strlen(name);
    if (gt == NULL) {
        return 0;
    }
    for (const char *p = t; p + n + 2 < gt; p++) {
        if ((p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n') && memcmp(p, name, n) == 0 && p[n] == '=' &&
            (p[n + 1] == '"' || p[n + 1] == '\'')) {
            const char  q = p[n + 1];
            const char *v = p + n + 2, *e = memchr(v, q, (size_t)(gt - v));
            if (e == NULL) {
                return 0;
            }
            const size_t l = (size_t)(e - v) < cap - 1 ? (size_t)(e - v) : cap - 1;
            memcpy(out, v, l);
            out[l] = '\0';
            return 1;
        }
    }
    return 0;
}

static void text_of_html(const char *s, const char *e, char *out, size_t cap);

/* Text as a person reads it: CDATA opened, entities resolved, tags out (a
 * description is HTML, usually escaped once more), spaces folded. */
static void text_of(const char *s, const char *e, char *out, size_t cap)
{
    while (s < e && (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t')) {
        s++;
    }
    if (e - s >= 12 && memcmp(s, "<![CDATA[", 9) == 0) {
        s += 9;
        for (const char *c = s; c + 3 <= e; c++) {
            if (memcmp(c, "]]>", 3) == 0) {
                e = c;
                break;
            }
        }
    } else {
        /* Escaped once for the XML: undo that first, so the HTML's tags show. */
        const size_t n   = (size_t)(e - s) < 6000 ? (size_t)(e - s) : 6000;
        char        *tmp = kmalloc(n * 3 + 1);
        if (tmp == NULL) {
            out[0] = '\0';
            return;
        }
        const size_t l = html_unescape(s, n, tmp, 0);
        text_of_html(tmp, tmp + l, out, cap);
        kfree(tmp);
        return;
    }
    text_of_html(s, e, out, cap);
}

static void text_of_html(const char *s, const char *e, char *out, size_t cap)
{
    /* Tags out, a space where each was. */
    const size_t n   = (size_t)(e - s) < 6000 ? (size_t)(e - s) : 6000;
    char        *raw = kmalloc(n + 1), *dec = kmalloc(n * 3 + 1);
    if (raw == NULL || dec == NULL) {
        kfree(raw), kfree(dec);
        out[0] = '\0';
        return;
    }
    size_t r = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '<') {
            while (i < n && s[i] != '>') {
                i++;
            }
            raw[r++] = ' ';
        } else {
            raw[r++] = s[i];
        }
    }
    const size_t l = html_unescape(raw, r, dec, 0);
    size_t       o = 0;
    int          space = 1;
    for (size_t i = 0; i < l && o + 1 < cap; i++) {
        const char c = dec[i] == '\n' || dec[i] == '\r' || dec[i] == '\t' ? ' ' : dec[i];
        if (c == ' ' && space) {
            continue;
        }
        out[o++] = c;
        space    = c == ' ';
    }
    while (o > 0 && out[o - 1] == ' ') {
        o--;
    }
    /* Not in the middle of a character, if it was cut. */
    while (o > 0 && ((unsigned char)out[o - 1] & 0xC0) == 0x80 && o + 1 >= cap) {
        o--;
    }
    out[o] = '\0';
    kfree(raw);
    kfree(dec);
}

static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static int digits(const char **p, int max)
{
    int v = 0, k = 0;
    while (k < max && **p >= '0' && **p <= '9') {
        v = v * 10 + (*(*p)++ - '0');
        k++;
    }
    return k > 0 ? v : -1;
}

/* "Tue, 23 Dec 2026 10:00:00 +0000" or "2026-12-23T10:00:00Z": seconds since 1970, or 0. */
static uint64_t parse_date(const char *s)
{
    while (*s == ' ' || *s == '\n') {
        s++;
    }
    int y, mo, d, h = 0, mi = 0, se = 0, zone = 0;
    if (s[0] >= '0' && s[0] <= '9' && s[4] == '-') { /* ISO 8601 */
        y = digits(&s, 4), s++, mo = digits(&s, 2), s++, d = digits(&s, 2);
        if (*s == 'T' || *s == ' ') {
            s++, h = digits(&s, 2), s++, mi = digits(&s, 2);
            if (*s == ':') {
                s++, se = digits(&s, 2);
            }
            while (*s == '.' || (*s >= '0' && *s <= '9')) {
                s++;
            }
            if (*s == '+' || *s == '-') {
                const int sign = *s++ == '-' ? -1 : 1;
                const int zh = digits(&s, 2);
                if (*s == ':') {
                    s++;
                }
                const int zm = digits(&s, 2);
                zone         = sign * (zh * 60 + (zm > 0 ? zm : 0));
            }
        }
    } else { /* RFC 822 */
        static const char *const months = "JanFebMarAprMayJunJulAugSepOctNovDec";
        const char *comma = strchr(s, ',');
        if (comma != NULL && comma - s < 12) {
            s = comma + 1;
        }
        while (*s == ' ') {
            s++;
        }
        d = digits(&s, 2);
        while (*s == ' ') {
            s++;
        }
        mo = 0;
        for (int i = 0; i < 12; i++) {
            if (memcmp(s, months + i * 3, 3) == 0) {
                mo = i + 1;
            }
        }
        s += 3;
        while (*s == ' ') {
            s++;
        }
        y = digits(&s, 4);
        y = y >= 0 && y < 100 ? y + 2000 : y;
        while (*s == ' ') {
            s++;
        }
        h = digits(&s, 2);
        if (*s == ':') {
            s++, mi = digits(&s, 2);
        }
        if (*s == ':') {
            s++, se = digits(&s, 2);
        }
        while (*s == ' ') {
            s++;
        }
        if (*s == '+' || *s == '-') {
            const int sign = *s++ == '-' ? -1 : 1;
            const int z = digits(&s, 4);
            zone        = sign * (z / 100 * 60 + z % 100);
        } else if (memcmp(s, "EST", 3) == 0 || memcmp(s, "CDT", 3) == 0) {
            zone = -5 * 60;
        } else if (memcmp(s, "EDT", 3) == 0) {
            zone = -4 * 60;
        } else if (memcmp(s, "PST", 3) == 0) {
            zone = -8 * 60;
        } else if (memcmp(s, "PDT", 3) == 0 || memcmp(s, "MST", 3) == 0) {
            zone = -7 * 60;
        }
    }
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || h < 0 || mi < 0) {
        return 0;
    }
    const int64_t t = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + (se > 0 ? se : 0) - zone * 60;
    return t > 0 ? (uint64_t)t : 0;
}

static void read_feed(job_t *j, int f, const char *xml, size_t len)
{
    const char *end = xml + len, *p;
    feed_t     *fd  = &j->feeds[f];
    /* Its name: the channel's or the feed's own title, before any item. */
    const char *first = tag(xml, end, "item");
    const char *ent   = tag(xml, end, "entry");
    first             = first == NULL || (ent != NULL && ent < first) ? ent : first;
    const char *in, *in_end;
    if (inside(xml, first != NULL ? first : end, "title", &in, &in_end)) {
        text_of(in, in_end, fd->title, sizeof(fd->title));
    }
    const int   atom = first != NULL && first == ent;
    const char *name = atom ? "entry" : "item";
    int         got  = 0;
    for (p = first; p != NULL && got < PER_FEED && j->nitems < ITEMS_MAX; p = tag(p + 1, end, name)) {
        const char *ie, *close;
        char        closing[12];
        ksnprintf(closing, sizeof(closing), "</%s", name);
        for (close = p + 1; close + strlen(closing) <= end && memcmp(close, closing, strlen(closing)) != 0; close++) {
        }
        ie        = close;
        story_t *it = &j->items[j->nitems];
        memset(it, 0, sizeof(*it));
        it->feed = f;
        if (inside(p, ie, "title", &in, &in_end)) {
            text_of(in, in_end, it->title, sizeof(it->title));
        }
        if (atom) {
            /* The link to read it at: rel="alternate", or one without rel. */
            for (const char *l = tag(p, ie, "link"); l != NULL && it->link[0] == '\0'; l = tag(l + 1, ie, "link")) {
                char rel[24] = "";
                attr(l, ie, "rel", rel, sizeof(rel));
                if (rel[0] == '\0' || strcmp(rel, "alternate") == 0) {
                    attr(l, ie, "href", it->link, sizeof(it->link));
                }
            }
        } else if (inside(p, ie, "link", &in, &in_end)) {
            text_of(in, in_end, it->link, sizeof(it->link));
        }
        static const char *const date_tags[] = { "pubDate", "updated", "published", "dc:date" };
        for (unsigned k = 0; k < 4 && it->when == 0; k++) {
            if (inside(p, ie, date_tags[k], &in, &in_end)) {
                char d[64];
                text_of(in, in_end, d, sizeof(d));
                it->when = parse_date(d);
            }
        }
        static const char *const sum_tags[] = { "description", "summary", "content", "content:encoded" };
        for (unsigned k = 0; k < 4 && it->summary[0] == '\0'; k++) {
            if (inside(p, ie, sum_tags[k], &in, &in_end)) {
                text_of(in, in_end, it->summary, sizeof(it->summary));
            }
        }
        if (it->title[0] != '\0' || it->link[0] != '\0') {
            j->nitems++;
            got++;
        }
        p = close;
    }
    fd->count = got;
    fd->state = 1;
}

static void job_main(void *arg)
{
    job_t *j = arg;
    for (int f = 0; f < j->nfeeds && !j->orphan; f++) {
        http_response_t r;
        memset(&r, 0, sizeof(r));
        if (http_request(HTTP_GET, j->feeds[f].url, NULL, &r, 4u << 20, 20000) != 0 || r.status != 200 || r.body == NULL) {
            j->feeds[f].state = 2;
            ksnprintf(j->feeds[f].error, sizeof(j->feeds[f].error), "%s",
                      r.error[0] != '\0' ? r.error : r.status != 0 ? "the server said no" : "no answer");
            http_free(&r);
            continue;
        }
        read_feed(j, f, (const char *)r.body, r.len);
        http_free(&r);
    }
    /* Newest first, across feeds; undated ones after. */
    for (int i = 1; i < j->nitems; i++) {
        story_t t = j->items[i];
        int    k = i - 1;
        while (k >= 0 && j->items[k].when < t.when) {
            j->items[k + 1] = j->items[k];
            k--;
        }
        j->items[k + 1] = t;
    }
    sched_preempt_disable();
    if (j->orphan) {
        sched_preempt_enable();
        kfree(j);
    } else {
        j->done = 1;
        sched_preempt_enable();
    }
    sched_exit();
}

/* -- the list of feeds -------------------------------------------------------------------- */

static void save_feeds(const feeds_t *m)
{
    char   buf[FEEDS_MAX * 410];
    size_t n = 0;
    for (int i = 0; i < m->nfeeds; i++) {
        n += (size_t)ksnprintf(buf + n, sizeof(buf) - n, "%s\n", m->feeds[i].url);
    }
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(FEEDS_FILE, NULL, buf, n, 0);
}

static void add_feed(feeds_t *m, const char *url)
{
    if (m->nfeeds == FEEDS_MAX || url[0] == '\0') {
        return;
    }
    for (int i = 0; i < m->nfeeds; i++) {
        if (strcmp(m->feeds[i].url, url) == 0) {
            return;
        }
    }
    feed_t *f = &m->feeds[m->nfeeds++];
    memset(f, 0, sizeof(*f));
    ksnprintf(f->url, sizeof(f->url), "%s", url);
}

static void load_feeds(feeds_t *m)
{
    char    *data;
    uint64_t len;
    m->nfeeds = 0;
    if (vfs_read_file(FEEDS_FILE, NULL, &data, &len) != VFS_OK) {
        for (unsigned i = 0; i < sizeof(starters) / sizeof(starters[0]); i++) {
            add_feed(m, starters[i]);
        }
        save_feeds(m);
        return;
    }
    for (char *line = data; line < data + len;) {
        char *e = line;
        while (e < data + len && *e != '\n') {
            e++;
        }
        *e = '\0';
        while (e > line && (e[-1] == '\r' || e[-1] == ' ')) {
            *--e = '\0';
        }
        if (line[0] != '\0' && line[0] != '#') {
            add_feed(m, line);
        }
        line = e + 1;
    }
    kfree(data);
}

static void refresh(window_t *w)
{
    feeds_t *m = F(w);
    if (m->job != NULL || m->nfeeds == 0) {
        return;
    }
    job_t *j = kzalloc(sizeof(job_t));
    if (j == NULL) {
        return;
    }
    j->nfeeds = m->nfeeds;
    for (int i = 0; i < m->nfeeds; i++) {
        ksnprintf(j->feeds[i].url, sizeof(j->feeds[i].url), "%s", m->feeds[i].url);
        ksnprintf(j->feeds[i].title, sizeof(j->feeds[i].title), "%s", m->feeds[i].title);
    }
    if (sched_create("feeds", job_main, j, SCHED_PRIO_SHELL) < 0) {
        kfree(j);
        return;
    }
    m->job = j;
    gui_redraw(w);
}

static uint32_t hash(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s != '\0'; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return h;
}

static int was_read(const feeds_t *m, const char *link)
{
    const uint32_t h = hash(link);
    for (int i = 0; i < m->nread; i++) {
        if (m->read[i] == h) {
            return 1;
        }
    }
    return 0;
}

/* -- drawing --------------------------------------------------------------------------- */

/* The items of the view, by index into m->items. */
static int view_items(const feeds_t *m, int *out, int cap)
{
    int n = 0;
    for (int i = 0; i < m->nitems && n < cap; i++) {
        if (m->view < 0 || m->items[i].feed == m->view) {
            out[n++] = i;
        }
    }
    return n;
}

static void ago(uint64_t when, char *out, size_t cap)
{
    const uint64_t now = timer_unix_time();
    if (when == 0) {
        out[0] = '\0';
    } else if (when + 60 > now) {
        ksnprintf(out, cap, "just now");
    } else if (when + 3600 > now) {
        ksnprintf(out, cap, "%lu min ago", (unsigned long)((now - when) / 60));
    } else if (when + 86400 > now) {
        ksnprintf(out, cap, "%lu h ago", (unsigned long)((now - when) / 3600));
    } else if (when + 7 * 86400 > now) {
        ksnprintf(out, cap, "%lu days ago", (unsigned long)((now - when) / 86400));
    } else {
        static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        rtc_time_t t;
        rtc_from_unix(when + (uint64_t)((int64_t)timer_zone() * 60), &t);
        ksnprintf(out, cap, "%u %s %u", (unsigned)t.day, mon[(t.month + 11) % 12], (unsigned)t.year);
    }
}

static const char *feed_name(const feed_t *f)
{
    if (f->title[0] != '\0') {
        return f->title;
    }
    url_t u;
    return url_parse(f->url, &u) ? f->url + (strstr(f->url, u.host) - f->url) : f->url;
}

static rect_t field_rect(const window_t *w)
{
    return rect_make(12, w->content->h - 50, SIDE_W - 24, 36);
}

static rect_t refresh_rect(const window_t *w)
{
    return rect_make(w->content->w - 120, 12, 104, 34);
}

static void w_draw(window_t *w, canvas_t *c)
{
    feeds_t     *m  = F(w);
    const int cw = w->content->w, ch = w->content->h;
    if (m == NULL) {
        return;
    }
    /* The feeds, down the side. */
    ui_sidebar(c, rect_make(0, 0, SIDE_W, ch));
    const int total = m->nitems;
    char      line[200];
    ksnprintf(line, sizeof(line), "%d", total);
    ui_sidebar_item(c, rect_make(8, 12, SIDE_W - 16, 32), ICON_FEEDS, "Everything", m->view < 0, m->hover_feed == -2);
    text_draw_right(c, face_regular, 11, SIDE_W - 22, 32, GFX_RGB(UI_TEXT3), line);
    text_draw(c, face_bold, 11, 20, 68, GFX_RGB(UI_TEXT3), "FOLLOWING");
    for (int i = 0; i < m->nfeeds; i++) {
        const feed_t *f = &m->feeds[i];
        const rect_t  r = rect_make(8, 78 + i * 34, SIDE_W - 16, 32);
        if (r.y + r.h > ch - 60) {
            break;
        }
        if (m->view == i) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, gfx_rgba(ui_accent, 60));
        } else if (m->hover_feed == i) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
        }
        gfx_circle(c, FX(r.x + 16), FX(r.y + 16), FX(4),
                   f->state == 2 ? GFX_RGB(UI_RED) : f->state == 1 ? GFX_RGB(UI_GREEN) : gfx_rgba(UI_INK, 60));
        text_draw_ex(c, face_regular, 13, r.x + 30, r.y + 21, GFX_RGB(UI_TEXT), feed_name(f), 0, r.w - 66);
        if (m->hover_feed == i) {
            text_draw_centered(c, face_regular, 16, r.x + r.w - 14, r.y + 22, GFX_RGB(m->hover_x ? UI_RED : UI_TEXT3), "\xC3\x97");
        } else if (f->state == 1) {
            ksnprintf(line, sizeof(line), "%d", f->count);
            text_draw_right(c, face_regular, 11, r.x + r.w - 8, r.y + 20, GFX_RGB(UI_TEXT3), line);
        }
    }
    const rect_t fr = field_rect(w);
    gfx_chamfer(c, fr.x, fr.y, fr.w, fr.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_FIELD));
    gfx_chamfer_stroke(c, fr.x, fr.y, fr.w, fr.h, FACET_BUTTON, CORNERS_ALL, m->typing ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 40));
    if (m->flen > 0) {
        /* The end of what is typed, if it is longer than the field. */
        const char *t  = m->field;
        while (text_width(face_regular, 12, t) > fr.w - 24 && *t != '\0') {
            t++;
        }
        const int tw = text_draw(c, face_regular, 12, fr.x + 10, fr.y + 23, GFX_RGB(UI_TEXT), t);
        if (m->typing) {
            gfx_fill(c, fr.x + 11 + tw, fr.y + 9, 2, fr.h - 18, GFX_RGB(ui_accent));
        }
    } else {
        text_draw(c, face_regular, 12, fr.x + 10, fr.y + 23, GFX_RGB(UI_TEXT3), "+ Follow a feed: paste its address");
        if (m->typing) {
            gfx_fill(c, fr.x + 10, fr.y + 9, 2, fr.h - 18, GFX_RGB(ui_accent));
        }
    }

    /* The view's head. */
    const int x0 = SIDE_W + 1, lw = cw - x0;
    gfx_fill(c, x0, 0, lw, ch, GFX_RGB(UI_WINDOW));
    text_draw_ex(c, face_bold, 18, x0 + 22, 36, GFX_RGB(UI_TEXT), m->view < 0 ? "Everything" : feed_name(&m->feeds[m->view]),
                 0, lw - 180);
    ui_button(c, refresh_rect(w), m->job != NULL ? "Fetching\xE2\x80\xA6" : "Refresh", 0, m->hover == -2);
    gfx_fill(c, x0, HEAD_H - 1, lw, 1, gfx_rgba(UI_INK, 24));

    static int idx[ITEMS_MAX];
    const int  n = view_items(m, idx, ITEMS_MAX);
    if (n == 0) {
        const char *why = m->job != NULL ? "Fetching the feeds\xE2\x80\xA6"
                          : m->view >= 0 && m->feeds[m->view].state == 2 ? m->feeds[m->view].error
                          : m->nfeeds == 0                               ? "Follow a feed to start: paste its address at the bottom left."
                                                                         : "Nothing here yet.";
        text_draw_centered(c, face_regular, 14, x0 + lw / 2, ch / 2, GFX_RGB(UI_TEXT2), why);
        return;
    }
    canvas_t lc = canvas_sub(c, x0, HEAD_H, lw, ch - HEAD_H);
    for (int r = m->scroll / ROW_H; r < n && r * ROW_H - m->scroll < ch - HEAD_H; r++) {
        const story_t *it   = &m->items[idx[r]];
        const int     y    = r * ROW_H - m->scroll;
        const int     read = was_read(m, it->link);
        if (r == m->sel) {
            gfx_chamfer(&lc, 10, y + 3, lw - 20, ROW_H - 6, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
        } else if (r == m->hover) {
            gfx_chamfer(&lc, 10, y + 3, lw - 20, ROW_H - 6, FACET_BUTTON, CORNERS_ALL, gfx_rgba(UI_INK, 14));
        }
        text_draw_ex(&lc, face_bold, 14, 24, y + 26, GFX_RGB(read ? UI_TEXT3 : UI_TEXT), it->title[0] != '\0' ? it->title : it->link, 0,
                     lw - 48);
        char when[32];
        ago(it->when, when, sizeof(when));
        ksnprintf(line, sizeof(line), "%s%s%s", feed_name(&m->feeds[it->feed]), when[0] != '\0' ? "  \xC2\xB7  " : "", when);
        text_draw_ex(&lc, face_bold, 11, 24, y + 45, GFX_RGB(read ? UI_TEXT3 : ui_accent), line, 0, lw - 48);
        text_draw_ex(&lc, face_regular, 12, 24, y + 63, GFX_RGB(UI_TEXT3), it->summary, 0, lw - 48);
    }
    ui_scrollbar(c, rect_make(cw - 8, HEAD_H + 4, 4, ch - HEAD_H - 8), n * ROW_H, ch - HEAD_H, m->scroll);
}

/* -- input ----------------------------------------------------------------------------- */

static void open_item(window_t *w, int r)
{
    feeds_t     *m = F(w);
    static int idx[ITEMS_MAX];
    const int  n = view_items(m, idx, ITEMS_MAX);
    if (r < 0 || r >= n) {
        return;
    }
    const story_t *it = &m->items[idx[r]];
    if (it->link[0] == '\0') {
        return;
    }
    if (!was_read(m, it->link)) {
        m->read[m->nread++ % 256] = hash(it->link);
        m->nread                  = m->nread > 256 ? 256 : m->nread;
    }
    web_open_url(it->link);
    gui_redraw(w);
}

static void keep_visible(window_t *w)
{
    feeds_t     *m = F(w);
    const int h = w->content->h - HEAD_H;
    if (m->sel * ROW_H < m->scroll) {
        m->scroll = m->sel * ROW_H;
    } else if ((m->sel + 1) * ROW_H > m->scroll + h) {
        m->scroll = (m->sel + 1) * ROW_H - h;
    }
}

static void w_event(window_t *w, const gui_event_t *e)
{
    feeds_t *m = F(w);
    if (m == NULL) {
        return;
    }
    static int idx[ITEMS_MAX];
    const int  n = view_items(m, idx, ITEMS_MAX);
    switch (e->type) {
    case GUI_MOUSE_MOVE: {
        int hf = -1, hx = 0, h = -1;
        if (e->x < SIDE_W) {
            if (e->y >= 12 && e->y < 44) {
                hf = -2;
            }
            const int i = (e->y - 78) / 34;
            if (e->y >= 78 && i < m->nfeeds) {
                hf = i;
                hx = e->x > SIDE_W - 40;
            }
        } else if (rect_contains(refresh_rect(w), e->x, e->y)) {
            h = -2;
        } else if (e->y >= HEAD_H) {
            h = (e->y - HEAD_H + m->scroll) / ROW_H;
            h = h < n ? h : -1;
        }
        if (hf != m->hover_feed || hx != m->hover_x || h != m->hover) {
            m->hover_feed = hf, m->hover_x = hx, m->hover = h;
            gui_redraw(w);
        }
        break;
    }
    case GUI_LEAVE:
        m->hover = m->hover_feed = -1;
        gui_redraw(w);
        break;
    case GUI_MOUSE_DOWN:
        m->typing = rect_contains(field_rect(w), e->x, e->y);
        if (m->hover_feed == -2) {
            m->view = -1, m->sel = 0, m->scroll = 0;
        } else if (m->hover_feed >= 0 && m->hover_x) {
            /* Unfollowed: off the list, its items with it. */
            const int f = m->hover_feed;
            memmove(&m->feeds[f], &m->feeds[f + 1], sizeof(feed_t) * (size_t)(m->nfeeds - f - 1));
            m->nfeeds--;
            int k = 0;
            for (int i = 0; i < m->nitems; i++) {
                if (m->items[i].feed != f) {
                    m->items[k] = m->items[i];
                    m->items[k].feed -= m->items[k].feed > f;
                    k++;
                }
            }
            m->nitems = k;
            m->view   = -1;
            m->hover_feed = -1;
            save_feeds(m);
        } else if (m->hover_feed >= 0) {
            m->view = m->hover_feed, m->sel = 0, m->scroll = 0;
        } else if (m->hover == -2) {
            refresh(w);
        } else if (m->hover >= 0) {
            m->sel = m->hover;
            open_item(w, m->sel);
        }
        gui_redraw(w);
        break;
    case GUI_WHEEL: {
        const int max = n * ROW_H - (w->content->h - HEAD_H);
        m->scroll += e->wheel * ROW_H;
        m->scroll = m->scroll > max ? max : m->scroll;
        m->scroll = m->scroll < 0 ? 0 : m->scroll;
        gui_redraw(w);
        break;
    }
    case GUI_KEY: {
        const uint16_t k = e->key;
        if (m->typing) {
            if (k == '\n') {
                if (m->flen > 0) {
                    char url[400];
                    ksnprintf(url, sizeof(url), "%s%s", strstr(m->field, "://") == NULL ? "https://" : "", m->field);
                    add_feed(m, url);
                    save_feeds(m);
                    m->flen = 0, m->field[0] = '\0', m->typing = 0;
                    refresh(w);
                }
            } else if (k == 0x1B) {
                m->typing = 0;
            } else if (k == '\b') {
                m->flen = m->flen > 0 ? m->flen - 1 : 0;
                m->field[m->flen] = '\0';
            } else if (k == 0x16) { /* Ctrl+V: the clipboard's first line */
                size_t      len;
                const char *clip = nysh_clipboard(&len);
                for (size_t i = 0; clip != NULL && i < len && clip[i] != '\n' && m->flen + 1 < (int)sizeof(m->field); i++) {
                    if ((unsigned char)clip[i] > 0x20) {
                        m->field[m->flen++] = clip[i];
                    }
                }
                m->field[m->flen] = '\0';
            } else if (k >= 0x20 && k < 0x7F && m->flen + 1 < (int)sizeof(m->field)) {
                m->field[m->flen++] = (char)k;
                m->field[m->flen]   = '\0';
            }
        } else if (k == KEY_DOWN || k == 'j') {
            m->sel = m->sel + 1 < n ? m->sel + 1 : m->sel;
            keep_visible(w);
        } else if (k == KEY_UP || k == 'k') {
            m->sel = m->sel > 0 ? m->sel - 1 : 0;
            keep_visible(w);
        } else if (k == '\n') {
            open_item(w, m->sel);
        } else if (k == 'r' || k == 'R' || k == KEY_F1 + 4) {
            refresh(w);
        }
        gui_redraw(w);
        break;
    }
    default: break;
    }
}

static void w_tick(window_t *w)
{
    feeds_t *m = F(w);
    if (m == NULL) {
        return;
    }
    job_t *j = m->job;
    if (j != NULL && j->done) {
        /* The new ones in, the names learned kept. */
        m->job = NULL;
        for (int i = 0; i < j->nfeeds && i < m->nfeeds; i++) {
            if (strcmp(m->feeds[i].url, j->feeds[i].url) == 0) {
                m->feeds[i] = j->feeds[i];
            }
        }
        m->nitems = j->nitems;
        memcpy(m->items, j->items, sizeof(story_t) * (size_t)j->nitems);
        m->fetched_ms = timer_now_ns() / 1000000;
        kfree(j);
        m->sel = m->sel < m->nitems ? m->sel : 0;
        gui_redraw(w);
    } else if (j != NULL) {
        gui_redraw(w);
    }
    if (m->job == NULL && m->fetched_ms != 0 && timer_now_ns() / 1000000 - m->fetched_ms > REFRESH_MS) {
        refresh(w);
    }
}

static void w_open(window_t *w)
{
    feeds_t *m = kzalloc(sizeof(feeds_t));
    if (m != NULL && (m->items = kzalloc(sizeof(story_t) * ITEMS_MAX)) == NULL) {
        kfree(m);
        m = NULL;
    }
    w->priv = m;
    if (m == NULL) {
        return;
    }
    m->view = -1, m->hover = m->hover_feed = -1;
    load_feeds(m);
    refresh(w);
}

static void w_close(window_t *w)
{
    feeds_t *m = F(w);
    if (m == NULL) {
        return;
    }
    if (m->job != NULL) {
        sched_preempt_disable();
        if (m->job->done) {
            sched_preempt_enable();
            kfree(m->job);
        } else {
            m->job->orphan = 1;
            sched_preempt_enable();
        }
    }
    kfree(m->items);
    kfree(m);
    w->priv = NULL;
}

const app_t app_feeds = {
    .name = "Feeds", .icon = ICON_FEEDS, .w = 980, .h = 660, .min_w = 700, .min_h = 420,
    .open = w_open, .draw = w_draw, .event = w_event, .tick = w_tick, .tick_ms = 250, .close = w_close,
};
