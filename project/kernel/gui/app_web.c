/* Web: the browser.
 *
 * A page is fetched, parsed, styled and laid out by a task of its own (the
 * engine is kernel/web/; every request goes through its fetch.c and the
 * cookie jar), and handed to the window whole; the desktop's task only
 * draws it, the items in view. The same task then fetches the page's
 * pictures - several at a time, PNG, JPEG, GIF, WebP and SVG - and the
 * window lays the page out again as they arrive, at most a few times a
 * second. fetch_main() is the whole of loading a page, from the address to
 * the laid-out document, in order.
 *
 * It depends on no one's service. The start page is its own; searches go to
 * DuckDuckGo's plain-HTML edition, which needs no script and keeps no
 * history, or wherever an address is typed. Pages' scripts run on nyrf's
 * own JavaScript engine, each page's on a task of its own (kernel/web/
 * script.c and dom.c; the hooks here are marked "Scripts:"), and F12 shows
 * what they wrote to the console. Cookies are kept as RFC 6265 says, so
 * logging in to a site works; about:cookies shows and clears them. The pages visited are in about:history. Both, and
 * each site's zoom, live in ~/.config/web.
 *
 * The address bar tells how a page came: a green lock when TLS (1.3 or 1.2)
 * and its certificate checked out. A page whose certificate does not is not
 * shown until the person says so, on a warning of its own; after that an
 * orange lock and a line under the toolbar say why. Typing in the bar
 * offers the bookmarks and visited pages that match.
 *
 * Forms work as a browser's do: every kind of field, a list that drops
 * down for a <select>, text edited with a caret, a selection, the clipboard
 * and the usual keys, Tab from field to field, Enter sending the form with
 * its default button, GET and POST, urlencoded or multipart with a file.
 * Text in the page is selected by dragging or a double click and copied
 * with Ctrl+C; the right button opens a menu for what is under it.
 *
 * Up to twelve pages as tabs, each with its history and its own load going
 * on whether it is in front or not. Ctrl+F finds in the page, Ctrl+D or the
 * star keeps a bookmark, Ctrl+Plus and Ctrl+Minus zoom, remembered per site.
 * A file that is not a page goes into ~/Downloads as it comes, its progress
 * at the foot of the window and in about:downloads. */

#include "web_priv.h"
#include "widgets.h"

#include <kernel/cookie.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/image.h>
#include <kernel/input.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/web.h>

#define TABS_H     36
#define BAR_H      52
#define FIND_H     40
#define STATUS_H   24
#define TABS_MAX   12
#define MATCH_MAX  512
#define HIST_MAX   50
#define CLOSED_MAX 10
#define IMAGES_MAX 160
#define WORKERS    3 /* picture fetchers beside the loader: four connections at once */
#define HOME       WEB_HOME
#define SEARCH     "https://lite.duckduckgo.com/lite/?q="
#define FIELD_CAP  2048
#define AREA_CAP   32768
#define DROP_ROW   26
#define DROP_ROWS  12
#define SUGG_ROW   40

/* -- loading, on its own task -------------------------------------------------------------- */

typedef struct {
    node_t *node;
    char    url[URL_MAX];
    int     w, h; /* the size the page asks for it at: what an SVG is drawn at */
} want_t;

/* One load: the page, then its pictures. Shared by the window and the
 * tasks working on it, and freed by whichever lets go of it last. */
typedef struct {
    char         url[URL_MAX];
    char         site[URL_MAX]; /* the page that asked for it, for Referer and SameSite; "" if typed */
    char         method[8];
    char        *body;          /* a form's, kmalloc'd */
    size_t       body_len;
    char         ctype[100];
    int          width, zoom;
    int          download;      /* <a download>: a file to keep, whatever it is */
    int          pushed;        /* the page before it went into the back list */
    volatile int refs;
    volatile int done, orphan, adopted;
    volatile int phase;         /* 0 asking, 1 laying out, 2 pictures, 3 all done */
    page_t      *page;
    http_response_t r;
    char         hop[URL_MAX];
    download_t  *dl;            /* the answer was a file, written as it came */
    int          as_file;       /* the answer is a file, but came compressed: written once whole */
    /* Pictures: what to fetch, what has come (taken by the window). */
    want_t       want[IMAGES_MAX];
    int          nwant;
    volatile int next_want, busy, ndone;
    struct {
        node_t    *node;
        surface_t *s;
        char      *svg; /* an SVG's source, kmalloc'd: drawn again at the size it is shown */
        size_t     svg_len;
    } got[IMAGES_MAX];
    volatile int ngot, nfailed;
    node_t      *failed[IMAGES_MAX];
} load_t;

static void free_page(page_t *p)
{
    if (p == NULL) {
        return;
    }
    /* Scripts: a page whose script task still runs is freed by that task, once it has stopped. */
    if (web_script_release(p, free_page)) {
        return;
    }
    arena_free(&p->layout_arena);
    for (int i = 0; i < p->nimages; i++) {
        surface_free(p->images[i].pixels);
        if (p->images[i].svg_owned) {
            kfree((char *)p->images[i].svg);
        }
    }
    kfree(p->items);
    kfree(p->links);
    kfree(p->images);
    arena_free(&p->arena);
    kfree(p);
}

static void load_release(load_t *l)
{
    sched_preempt_disable();
    const int left = --l->refs;
    sched_preempt_enable();
    if (left > 0) {
        return;
    }
    for (int i = 0; i < l->ngot; i++) {
        surface_free(l->got[i].s);
        kfree(l->got[i].svg);
    }
    if (!l->adopted) {
        free_page(l->page);
    }
    kfree(l->body);
    kfree(l);
}

static int is_type(const char *t, const char *want)
{
    return strncmp(t, want, strlen(want)) == 0;
}

static int lower_c(int ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
}

static int eq_ci(const char *a, const char *b)
{
    if (a == NULL) {
        return 0;
    }
    for (; *a != '\0' && *b != '\0'; a++, b++) {
        if (lower_c((unsigned char)*a) != lower_c((unsigned char)*b)) {
            return 0;
        }
    }
    return *a == '\0' && *b == '\0';
}

/* What a browser shows itself; anything else is a file to keep. */
static int displayable(const char *t)
{
    return t[0] == '\0' || is_type(t, "text/") || is_type(t, "application/xhtml") || is_type(t, "image/") ||
           is_type(t, "application/xml") || is_type(t, "application/json") || is_type(t, "application/rss") ||
           is_type(t, "application/atom");
}

/* The answer's head is in: a page is kept to be shown, a file streamed to disk. */
static int page_head(void *ctx, int status, const char *head)
{
    load_t *l = ctx;
    char    type[100] = "", cd[300] = "", enc[32] = "";
    (void)status;
    if (http_head_field(head, "content-type", type, sizeof(type))) {
        for (char *c = type; *c != '\0'; c++) {
            *c = (char)lower_c((unsigned char)*c);
            if (*c == ';' || *c == ' ') {
                *c = '\0';
                break;
            }
        }
    }
    const int attach = http_head_field(head, "content-disposition", cd, sizeof(cd)) && strstr(cd, "attachment") != NULL;
    if (!l->download && !attach && displayable(type)) {
        return 0;
    }
    if (http_head_field(head, "content-encoding", enc, sizeof(enc)) && strncmp(enc, "gzip", 4) == 0) {
        l->as_file = 1; /* kept whole, so it is undone before it is written */
        return 0;
    }
    l->dl = web_download_begin(l->hop[0] != '\0' ? l->hop : l->url, head, type);
    return l->dl != NULL;
}

static int page_data(void *ctx, const uint8_t *p, size_t n)
{
    load_t *l = ctx;
    return web_download_write(l->dl, p, n);
}

static void add_sheet(css_t *css, load_t *l, const char *href, const char *base)
{
    char url[URL_MAX];
    if (!web_resolve(base, href, url, sizeof(url))) {
        return;
    }
    http_response_t r;
    const fetch_req_t q = {
        .url = url, .site = l->r.url, .accept = "text/css,*/*;q=0.1", .max = 4u << 20, .timeout_ms = 10000, .cache = 1,
    };
    const int e = web_fetch(&q, &r);
    if (e == 0 && r.status == 200 && r.body != NULL) {
        css_add(css, (const char *)r.body, r.len);
    } else {
        /* Said on the serial line: a page that looks wrong often lost a sheet. */
        char line[300];
        ksnprintf(line, sizeof(line), "[web]   style sheet %.120s: %s (%d)\n", url, e != 0 ? r.error : "not 200", r.status);
        serial_puts(line);
    }
    http_free(&r);
}

/* Style sheets, in the order the page has them. */
static void sheets(css_t *css, load_t *l, node_t *n, const char *base, int *count, int depth)
{
    for (node_t *c = n->first; c != NULL && depth < 200; c = c->next) {
        if (c->type != NODE_ELEMENT || l->orphan) {
            continue;
        }
        if (c->tag == TAG_STYLE && c->first != NULL && c->first->text != NULL) {
            const char *media = node_attr(c, "media");
            if (media == NULL || strstr(media, "print") == NULL) {
                css_add(css, c->first->text, strlen(c->first->text));
            }
        } else if (c->tag == TAG_LINK && *count < 40) {
            const char *rel = node_attr(c, "rel"), *href = node_attr(c, "href"), *media = node_attr(c, "media");
            if (rel != NULL && strstr(rel, "stylesheet") != NULL && strstr(rel, "alternate") == NULL && href != NULL &&
                (media == NULL || strstr(media, "print") == NULL)) {
                (*count)++;
                add_sheet(css, l, href, base);
            }
        } else {
            sheets(css, l, c, base, count, depth + 1);
        }
    }
}

/* One candidate of a srcset: the one nearest to want pixels wide, or 1x. */
static int from_srcset(const char *set, int want, char *out, size_t cap)
{
    int best_w = 0, have = 0;
    for (const char *p = set; p != NULL && *p != '\0';) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t') {
            p++;
        }
        const char *u = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && !(*p == ',' && (p[1] == ' ' || p[1] == '\0'))) {
            p++;
        }
        const size_t ul = (size_t)(p - u);
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        int v = 0;
        char unit = 'x';
        const char *d = p;
        while (*d >= '0' && *d <= '9') {
            v = v * 10 + (*d++ - '0');
        }
        if (*d == '.') {
            while (*++d >= '0' && *d <= '9') {
            }
        }
        if (*d == 'w' || *d == 'x') {
            unit = *d;
        }
        if (unit == 'x') {
            v = v <= 0 ? 1 : v;
            v = v * want; /* as a width, so the two kinds compare */
        }
        while (*p != '\0' && *p != ',') {
            p++;
        }
        if (ul == 0 || ul >= cap) {
            continue;
        }
        /* The smallest at least as wide as wanted, else the widest. */
        const int better = !have || (v >= want && (best_w < want || v < best_w)) || (best_w < want && v > best_w);
        if (better) {
            memcpy(out, u, ul);
            out[ul] = '\0';
            best_w  = v;
            have    = 1;
        }
    }
    return have;
}

/* Which address a picture is fetched from: <picture>'s sources, srcset, src,
 * and the attributes lazy-loading pages keep the real one in. */
static int picture_source(const node_t *img, int want, char *out, size_t cap)
{
    if (img->parent != NULL && img->parent->tag == TAG_PICTURE) {
        for (const node_t *s = img->parent->first; s != NULL && s != img; s = s->next) {
            if (s->tag != TAG_SOURCE) {
                continue;
            }
            const char *type = node_attr(s, "type"), *media = node_attr(s, "media");
            if (type != NULL && !is_type(type, "image/webp") && !is_type(type, "image/png") &&
                !is_type(type, "image/jpeg") && !is_type(type, "image/gif") && !is_type(type, "image/svg")) {
                continue; /* AVIF, JPEG XL */
            }
            if (media != NULL && strstr(media, "max-width") != NULL) {
                continue; /* a phone's picture */
            }
            const char *set = node_attr(s, "srcset");
            if (set == NULL) {
                set = node_attr(s, "data-srcset");
            }
            if (set != NULL && from_srcset(set, want, out, cap)) {
                return 1;
            }
        }
    }
    static const char *const lazy[] = { "data-src", "data-lazy-src", "data-original", "data-url", "data-hi-res-src" };
    const char *src = node_attr(img, "src");
    const int   placeholder = src == NULL || src[0] == '\0' || strncmp(src, "data:", 5) == 0;
    if (placeholder) {
        for (unsigned i = 0; i < sizeof(lazy) / sizeof(lazy[0]); i++) {
            const char *v = node_attr(img, lazy[i]);
            if (v != NULL && v[0] != '\0') {
                ksnprintf(out, cap, "%s", v);
                return 1;
            }
        }
    }
    const char *set = node_attr(img, "srcset");
    if (set == NULL && placeholder) {
        set = node_attr(img, "data-srcset");
    }
    if (set != NULL && from_srcset(set, want, out, cap)) {
        return 1;
    }
    if (src != NULL && src[0] != '\0') {
        ksnprintf(out, cap, "%s", src);
        return 1;
    }
    return 0;
}

static void collect_images(load_t *l, node_t *n, const char *base, int depth)
{
    for (node_t *c = n->first; c != NULL && l->nwant < IMAGES_MAX && depth < 200; c = c->next) {
        if (c->type != NODE_ELEMENT || (c->style != NULL && c->style->display == D_NONE)) {
            continue;
        }
        if (c->tag == TAG_IMG || (c->tag == TAG_INPUT && eq_ci(node_attr(c, "type"), "image"))) {
            const style_t *s    = c->style;
            const int      want = s != NULL && s->width != LEN_AUTO && s->width > 0 ? s->width : 600;
            char           src[URL_MAX];
            want_t        *wt = &l->want[l->nwant];
            if (picture_source(c, want, src, sizeof(src)) && web_resolve(base, src, wt->url, URL_MAX)) {
                wt->node = c;
                wt->w    = s != NULL && s->width != LEN_AUTO && s->width > 0 ? s->width : 0;
                wt->h    = s != NULL && s->height != LEN_AUTO && s->height > 0 ? s->height : 0;
                l->nwant++;
            }
        }
        collect_images(l, c, base, depth + 1);
    }
}

/* Parsed, styled, laid out: the one place a document becomes a page.
 * *scripted says its scripts hold it, to be let go once its pictures are
 * known (web_script_end). */
static page_t *build_page(load_t *l, char *html, size_t hlen, int *scripted)
{
    page_t *p = kzalloc(sizeof(page_t));
    if (p == NULL) {
        return NULL;
    }
    p->doc.arena = &p->arena;
    p->zoom      = l->zoom;
    ksnprintf(p->doc.base, sizeof(p->doc.base), "%s", l->r.url);
    html_parse(&p->doc, html, hlen);
    if (strcmp(p->doc.base, l->r.url) != 0) {
        char b[URL_MAX];
        if (web_resolve(l->r.url, p->doc.base, b, sizeof(b))) {
            ksnprintf(p->doc.base, sizeof(p->doc.base), "%s", b);
        }
    }
    l->phase   = 1;
    const int z = l->zoom > 0 ? l->zoom : 100;
    css_t    *c = css_new(&p->arena, l->width * 100 / z);
    int       nsheets = 0;
    if (c != NULL && p->doc.root != NULL) {
        css_set_zoom(c, z);
        sheets(c, l, p->doc.root, p->doc.base, &nsheets, 0);
    }
    p->css = c;
    css_apply(c, &p->doc);
    /* Scripts: the page's own run here, before its first layout (at this
     * width, for what they measure); the page is shared from then on. */
    p->width  = l->width;
    *scripted = web_script_begin(p, c, l->r.url[0] != '\0' ? l->r.url : l->url);
    layout_page(p, l->width);
    return p;
}

/* The pictures in turn, by whichever task asks for the next first. */
static void fetch_pictures(load_t *l)
{
    for (;;) {
        sched_preempt_disable();
        const int i = l->orphan ? l->nwant : l->next_want++;
        sched_preempt_enable();
        if (i >= l->nwant) {
            return;
        }
        http_response_t r;
        surface_t      *s   = NULL;
        char           *svg = NULL;
        size_t          svg_len = 0;
        const fetch_req_t q = {
            .url        = l->want[i].url,
            .site       = l->r.url,
            .accept     = "image/webp,image/png,image/jpeg,image/gif,image/svg+xml,image/*;q=0.8,*/*;q=0.5",
            .max        = 8u << 20,
            .timeout_ms = 15000,
            .cache      = 1,
        };
        if (web_fetch(&q, &r) == 0 && r.status == 200 && r.body != NULL) {
            const char *why = NULL;
            s               = image_decode(r.body, r.len, l->want[i].w, l->want[i].h, &why);
            if (s != NULL && image_kind(r.body, r.len) == IMG_SVG) {
                svg     = (char *)r.body; /* kept: the body is the source */
                svg_len = r.len;
                r.body  = NULL;
            }
        }
        http_free(&r);
        /* A picture far larger than a window ever shows it: halved, to save memory. */
        while (s != NULL && (s->w > 2400 || s->h > 2400)) {
            surface_t *h = gfx_half(s);
            surface_free(s);
            s = h;
        }
        sched_preempt_disable();
        if (s != NULL && l->ngot < IMAGES_MAX) {
            l->got[l->ngot].node    = l->want[i].node;
            l->got[l->ngot].s       = s;
            l->got[l->ngot].svg     = svg;
            l->got[l->ngot].svg_len = svg_len;
            l->ngot++;
        } else {
            surface_free(s);
            kfree(svg);
            if (l->nfailed < IMAGES_MAX) {
                l->failed[l->nfailed++] = l->want[i].node;
            }
        }
        l->ndone++;
        sched_preempt_enable();
    }
}

static void picture_done(load_t *l)
{
    sched_preempt_disable();
    if (--l->busy == 0) {
        l->phase = 3;
        if (!l->orphan && l->page != NULL) {
            web_script_loaded(l->page); /* Scripts: the window's load event */
        }
    }
    sched_preempt_enable();
}

static void picture_task(void *arg)
{
    load_t *l = arg;
    fetch_pictures(l);
    picture_done(l);
    load_release(l);
    sched_exit();
}

/* Loading a page, from its address to its pictures. */
static void fetch_main(void *arg)
{
    load_t *l     = arg;
    char   *html  = NULL;
    size_t  hlen  = 0;
    int     visit = 0; /* a page of the web's, not of Web's own: into history */
    if (strncmp(l->url, "about:", 6) == 0) {
        html = web_about_page(l->url, &hlen);
        if (html == NULL) {
            html = web_error_page(l->url, "Web has no page of that name", &hlen);
        }
        ksnprintf(l->r.url, sizeof(l->r.url), "%s", l->url);
        l->r.status = 200;
    } else {
        const int   source = strncmp(l->url, "view-source:", 12) == 0;
        const char *url    = source ? l->url + 12 : l->url;
        const fetch_req_t q  = {
            .method       = l->method[0] != '\0' ? l->method : NULL,
            .url          = url,
            .body         = l->body,
            .body_len     = l->body_len,
            .content_type = l->ctype[0] != '\0' ? l->ctype : NULL,
            .site         = l->site[0] != '\0' ? l->site : NULL,
            .navigation   = 1,
            .max          = 16u << 20,
            .timeout_ms   = 30000,
            .on_head      = source ? NULL : page_head,
            .on_data      = source ? NULL : page_data,
            .ctx          = l,
            .hop          = l->hop,
        };
        const int e = web_fetch(&q, &l->r);
        url_t     u;
        const int known = url_parse(l->r.url, &u);
        if (l->dl != NULL) {
            web_download_end(l->dl, e == 0 && !l->r.stopped, l->r.error[0] != '\0' ? l->r.error : "the connection broke");
        } else if (e != 0) {
            html = web_error_page(url, l->r.error, &hlen);
        } else if (l->as_file) {
            download_t *d = web_download_begin(l->r.url, l->r.head, l->r.type);
            web_download_write(d, l->r.body, l->r.len);
            web_download_end(d, 1, NULL);
            l->dl = d;
        } else if (l->r.secure && !l->r.verified && known && !web_cert_allowed(u.host)) {
            html = web_cert_page(l->r.url, l->r.trust, &hlen);
        } else if (source) {
            html = web_source_page(l->r.url, l->r.body, l->r.len, &hlen);
            char v[URL_MAX];
            ksnprintf(v, sizeof(v), "view-source:%s", l->r.url);
            ksnprintf(l->r.url, sizeof(l->r.url), "%s", v);
        } else {
            const char *t = l->r.type;
            if (t[0] == '\0' || is_type(t, "text/html") || is_type(t, "application/xhtml")) {
                html      = (char *)l->r.body;
                hlen      = l->r.len;
                l->r.body = NULL;
                visit     = 1;
            } else if (is_type(t, "image/")) {
                web_cache_keep(l->r.url, &l->r); /* the picture the page will ask for, at once */
                html = web_image_page(l->r.url, &hlen);
            } else {
                html = web_text_page(l->r.body, l->r.len, &hlen);
                visit = 1;
            }
        }
        http_free(&l->r);
    }

    page_t *p        = NULL;
    int     scripted = 0;
    if (l->dl == NULL && html != NULL) {
        p = build_page(l, html, hlen, &scripted);
        if (p != NULL && visit) {
            web_history_add(l->r.url, p->doc.title[0] != '\0' ? p->doc.title : l->r.url);
        }
        if (p != NULL) {
            collect_images(l, p->doc.root, p->doc.base, 0);
        }
        if (scripted) {
            web_script_end(p); /* Scripts: laid out once; the window may have it */
        }
    }
    kfree(html);
    sched_preempt_disable();
    l->page  = p;
    l->phase = 2;
    l->done  = 1;
    l->busy  = 1;
    sched_preempt_enable();

    /* The pictures: this task and a few more, each taking the next. */
    for (int k = 0; k < WORKERS && k + 1 < l->nwant && !l->orphan; k++) {
        sched_preempt_disable();
        l->refs++;
        l->busy++;
        sched_preempt_enable();
        if (sched_create("web-img", picture_task, l, SCHED_PRIO_SHELL) < 0) {
            sched_preempt_disable();
            l->refs--;
            l->busy--;
            sched_preempt_enable();
            break;
        }
    }
    fetch_pictures(l);
    picture_done(l);
    load_release(l);
    sched_exit();
}

/* -- the window ------------------------------------------------------------------------------------ */

typedef struct {
    char url[URL_MAX];
    int  scroll;
} hist_t;

typedef struct {
    int item, off; /* a place in the page's text: an item, and a byte in it */
} tpos_t;

typedef struct {
    page_t  *page;
    char     url[URL_MAX];
    int      secure, verified;
    char     trust[96];
    int      scroll, want_scroll;
    char     want_anchor[128];
    hist_t   back[HIST_MAX], fwd[HIST_MAX];
    int      nback, nfwd;
    load_t  *load;
    uint64_t load_t0;
    int      relayout;          /* pictures came, or the width changed: lay out again */
    uint64_t last_layout_ms;
    int      zoom;
    /* The address bar, being edited. */
    char     addr[URL_MAX];
    int      addr_focus, addr_caret, addr_anchor;
    int      hover_link, hover_btn;
    int      pressed_link;
    int      dragging_bar, drag_y0, drag_scroll0;
    /* The focused field: its caret and the other end of its selection, in
     * bytes of its value, and how far its text is scrolled. */
    int      caret, anchor, fsx, fsy;
    int      field_drag;
    node_t  *pressed_field;
    /* Text selected in the page. */
    int      sel;               /* there is a selection */
    tpos_t   sel_a, sel_b;      /* where it began, where it ends now */
    int      selecting, press_x, press_y, pressed;
    /* An open <select>'s list. */
    node_t  *drop;
    int      drop_hover, drop_scroll;
    /* A line at the foot of the window for a few seconds. */
    char     notice[120];
    uint64_t notice_until;
    int      key_told;          /* Scripts: the key being handled was told them (1 if they took it), -1 not yet */
} web_t;

/* The window: its tabs, the find bar, the suggestions, the context menu's subject. */
typedef struct {
    web_t *tab[TABS_MAX];
    int    n, cur;
    int    hover_tab, hover_close, hover_plus, hover_star;
    int    find, find_typing;
    int    console;            /* Scripts: F12, the page's console */
    char   q[64];
    int    qn, q_caret, q_anchor;
    int    match, nmatch;
    struct {
        int item, off;
    } m[MATCH_MAX];
    suggestion_t sugg[SUGGEST_MAX];
    int          nsugg, sugg_pick, sugg_hover;
    char         menu_link[URL_MAX], menu_image[URL_MAX];
    int          menu_on_field;
    char         closed[CLOSED_MAX][URL_MAX];
    int          nclosed;
} bw_t;

static bw_t *BW(const window_t *w)
{
    return (bw_t *)w->priv;
}

/* The tab in front. */
static web_t *W(const window_t *w)
{
    const bw_t *bw = BW(w);
    return bw != NULL && bw->n > 0 ? bw->tab[bw->cur] : NULL;
}

static int chrome_h(const window_t *w)
{
    const bw_t *bw = BW(w);
    return TABS_H + BAR_H + (bw != NULL && bw->find ? FIND_H : 0);
}

static int page_w(const window_t *w)
{
    return w->content->w - 12; /* the scroll bar's room */
}

static int cert_line(const web_t *b)
{
    return b->secure && !b->verified && b->page != NULL && strncmp(b->url, "https:", 6) == 0;
}

static int page_h(const window_t *w)
{
    const web_t *b = W(w);
    return w->content->h - chrome_h(w) - (cert_line(b) ? STATUS_H : 0);
}

static int page_top(const window_t *w)
{
    const web_t *b = W(w);
    return chrome_h(w) + (cert_line(b) ? STATUS_H : 0);
}

static void drop_load(web_t *b)
{
    if (b->load == NULL) {
        return;
    }
    load_t *l = b->load;
    b->load   = NULL;
    sched_preempt_disable();
    l->orphan = 1;
    sched_preempt_enable();
    load_release(l);
}

static void set_addr(web_t *b, const char *s)
{
    ksnprintf(b->addr, sizeof(b->addr), "%s", strcmp(s, HOME) == 0 ? "" : s);
    b->addr_caret = b->addr_anchor = (int)strlen(b->addr);
}

static void notice(web_t *b, const char *s)
{
    ksnprintf(b->notice, sizeof(b->notice), "%s", s);
    b->notice_until = timer_now_ns() / 1000000 + 3500;
}

/* -- going places ---------------------------------------------------------------------------- */

/* Where to, and how: a link (site is the page it was on), a form sent, an
 * address typed (site NULL). */
typedef struct {
    const char *url;
    const char *site;
    const char *method; /* NULL: GET */
    const void *body;
    size_t      body_len;
    const char *ctype;
    int         download;
} go_t;

static void navigate_ex(window_t *w, const go_t *g, int remember)
{
    web_t *b = W(w);
    if (strncmp(g->url, "about:proceed?", 14) == 0) {
        /* The warning's "open it anyway": this host trusted, this session. */
        char  target[URL_MAX];
        url_t u;
        ksnprintf(target, sizeof(target), "%s", g->url + 14);
        if (url_parse(target, &u)) {
            web_cert_allow(u.host);
        }
        const go_t again = { .url = target };
        navigate_ex(w, &again, 0);
        return;
    }
    drop_load(b);
    load_t *l = kzalloc(sizeof(load_t));
    if (l == NULL) {
        return;
    }
    if (remember && b->url[0] != '\0') {
        if (b->nback == HIST_MAX) {
            memmove(b->back, b->back + 1, sizeof(hist_t) * (HIST_MAX - 1));
            b->nback--;
        }
        ksnprintf(b->back[b->nback].url, URL_MAX, "%s", b->url);
        b->back[b->nback++].scroll = b->scroll;
        b->nfwd                    = 0;
        l->pushed                  = 1;
    }
    ksnprintf(l->url, sizeof(l->url), "%s", g->url);
    ksnprintf(l->site, sizeof(l->site), "%s", g->site != NULL ? g->site : "");
    ksnprintf(l->method, sizeof(l->method), "%s", g->method != NULL ? g->method : "");
    ksnprintf(l->ctype, sizeof(l->ctype), "%s", g->ctype != NULL ? g->ctype : "");
    if (g->body != NULL && g->body_len > 0) {
        l->body = kmalloc(g->body_len + 1);
        if (l->body != NULL) {
            memcpy(l->body, g->body, g->body_len);
            l->body[g->body_len] = '\0';
            l->body_len          = g->body_len;
        }
    }
    l->download = g->download;
    l->width    = page_w(w);
    l->zoom     = web_zoom_of(strncmp(g->url, "view-source:", 12) == 0 ? g->url + 12 : g->url);
    l->refs     = 2; /* the window's, and the loader's */
    if (sched_create("web", fetch_main, l, SCHED_PRIO_SHELL) < 0) {
        kfree(l->body);
        kfree(l);
        return;
    }
    b->load       = l;
    b->load_t0    = timer_now_ns();
    b->addr_focus = 0;
    BW(w)->nsugg  = 0;
    set_addr(b, g->url);
    gui_redraw(w);
}

static void navigate(window_t *w, const char *url, int remember)
{
    const go_t g = { .url = url };
    navigate_ex(w, &g, remember);
}

/* What was typed: an address, or words to search for. */
static void go_typed(window_t *w, const char *typed)
{
    while (*typed == ' ') {
        typed++;
    }
    if (*typed == '\0') {
        navigate(w, HOME, 1);
        return;
    }
    char url[URL_MAX];
    int  has_space = strchr(typed, ' ') != NULL, has_dot = strchr(typed, '.') != NULL;
    if (strstr(typed, "://") != NULL || strncmp(typed, "about:", 6) == 0 || strncmp(typed, "view-source:", 12) == 0) {
        ksnprintf(url, sizeof(url), "%s", typed);
    } else if (typed[0] == '/' || typed[0] == '~') {
        /* A path: a file of this computer's. */
        ksnprintf(url, sizeof(url), "file://%s%s", typed[0] == '~' ? NYSH_HOME : "", typed[0] == '~' ? typed + 1 : typed);
    } else if (!has_space && (has_dot || strncmp(typed, "localhost", 9) == 0)) {
        /* An address without its scheme: plain HTTP for a local one. */
        const int local = strncmp(typed, "localhost", 9) == 0 || strncmp(typed, "10.", 3) == 0 ||
                          strncmp(typed, "192.168.", 8) == 0 || strncmp(typed, "127.", 4) == 0;
        ksnprintf(url, sizeof(url), "%s://%s", local ? "http" : "https", typed);
    } else {
        size_t o = (size_t)ksnprintf(url, sizeof(url), "%s", SEARCH);
        for (const char *c = typed; *c != '\0' && o + 4 < sizeof(url); c++) {
            const uint8_t ch = (uint8_t)*c;
            if (ch == ' ') {
                url[o++] = '+';
            } else if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_') {
                url[o++] = (char)ch;
            } else {
                static const char hex[] = "0123456789ABCDEF";
                url[o++] = '%', url[o++] = hex[ch >> 4], url[o++] = hex[ch & 15];
            }
        }
        url[o] = '\0';
    }
    navigate(w, url, 1);
}

static web_t *tab_make(void)
{
    web_t *b = kzalloc(sizeof(web_t));
    if (b != NULL) {
        b->hover_link   = -1;
        b->pressed_link = -1;
        b->zoom         = 100;
    }
    return b;
}

static void tab_free(web_t *b)
{
    drop_load(b);
    free_page(b->page);
    kfree(b);
}

static void find_matches(window_t *w);

/* The tab in front changed: its title, its layout at this width, what the
 * find bar finds in it. */
static void tab_shown(window_t *w)
{
    web_t *b = W(w);
    if (b->page != NULL && b->page->width != page_w(w)) {
        b->relayout = 1;
    }
    gui_set_title(w, b->page != NULL && b->page->doc.title[0] != '\0' ? b->page->doc.title : "Web");
    BW(w)->nsugg = 0;
    find_matches(w);
    gui_redraw(w);
}

/* A new tab after the one in front, going to g: in front itself, or behind. */
static int tab_open_go(window_t *w, const go_t *g, int front)
{
    bw_t *bw = BW(w);
    if (bw->n == TABS_MAX) {
        gui_notify("Web", "Twelve tabs are open: close one to open another.");
        return -1;
    }
    web_t *b = tab_make();
    if (b == NULL) {
        return -1;
    }
    const int at  = bw->n == 0 ? 0 : bw->cur + 1;
    const int was = bw->cur;
    memmove(&bw->tab[at + 1], &bw->tab[at], sizeof(bw->tab[0]) * (size_t)(bw->n - at));
    bw->tab[at] = b;
    bw->n++;
    bw->cur = at;
    navigate_ex(w, g, 0);
    if (!front && bw->n > 1) {
        bw->cur = was;
    } else if (strcmp(g->url, HOME) == 0) {
        /* A new tab, as Safari's: the address bar has the keys, so an
         * address can be typed at once. */
        b->addr_focus = 1;
    }
    tab_shown(w);
    return at;
}

static int tab_open(window_t *w, const char *url, int front)
{
    const go_t g = { .url = url };
    return tab_open_go(w, &g, front);
}

static void tab_close(window_t *w, int i)
{
    bw_t *bw = BW(w);
    web_t *t = bw->tab[i];
    if (t->url[0] != '\0' && strcmp(t->url, HOME) != 0) {
        if (bw->nclosed == CLOSED_MAX) {
            memmove(bw->closed, bw->closed + 1, sizeof(bw->closed[0]) * (CLOSED_MAX - 1));
            bw->nclosed--;
        }
        ksnprintf(bw->closed[bw->nclosed++], URL_MAX, "%s", t->url);
    }
    if (bw->n == 1) {
        navigate(w, HOME, 1); /* the last: the start page, not an empty window */
        return;
    }
    tab_free(t);
    memmove(&bw->tab[i], &bw->tab[i + 1], sizeof(bw->tab[0]) * (size_t)(bw->n - i - 1));
    bw->n--;
    if (bw->cur > i || bw->cur >= bw->n) {
        bw->cur--;
    }
    bw->cur = bw->cur < 0 ? 0 : bw->cur;
    tab_shown(w);
}

static void tab_switch(window_t *w, int i)
{
    bw_t *bw = BW(w);
    if (i >= 0 && i < bw->n && i != bw->cur) {
        bw->cur = i;
        tab_shown(w);
    }
}

void web_open_url(const char *url)
{
    window_t *w = gui_open(&app_web);
    if (w == NULL || W(w) == NULL) {
        return;
    }
    /* Into the tab in front if it holds nothing yet, a new one if it does. */
    web_t *b = W(w);
    if ((b->url[0] == '\0' || strcmp(b->url, HOME) == 0) && (b->load == NULL || strcmp(b->load->url, HOME) == 0)) {
        navigate(w, url, 1);
    } else {
        tab_open(w, url, 1);
    }
}

static void history_go(window_t *w, int forward)
{
    web_t *b = W(w);
    if (forward ? b->nfwd == 0 : b->nback == 0) {
        return;
    }
    hist_t *from = forward ? &b->fwd[--b->nfwd] : &b->back[--b->nback];
    hist_t *to   = forward ? b->back : b->fwd;
    int    *nto  = forward ? &b->nback : &b->nfwd;
    if (*nto < HIST_MAX) {
        ksnprintf(to[*nto].url, URL_MAX, "%s", b->url);
        to[(*nto)++].scroll = b->scroll;
    }
    const int scroll = from->scroll;
    char      url[URL_MAX];
    ksnprintf(url, sizeof(url), "%s", from->url);
    navigate(w, url, 0);
    b->want_scroll = scroll;
}

static void reload(window_t *w)
{
    web_t *b = W(w);
    if (b->url[0] == '\0') {
        return;
    }
    const int s = b->scroll;
    char      url[URL_MAX];
    ksnprintf(url, sizeof(url), "%s", b->url);
    navigate(w, url, 0);
    b->want_scroll = s;
}

static void stop(window_t *w)
{
    web_t *b = W(w);
    drop_load(b);
    set_addr(b, b->url[0] != '\0' ? b->url : HOME);
    gui_redraw(w);
}

/* -- the page's events, for its scripts -----------------------------------------------------------
 *
 * Scripts: each event goes from one place. A click on a link or a control
 * goes through web_script_click() - when the page has scripts they have it,
 * and with it the choice of what it does: they follow the link or send the
 * form themselves (a request, script_requests()) unless a handler forbids
 * it. A key goes through tell_key(), once whoever handles it; a <select>'s
 * new choice through page_event(). A box is ticked here before its click is
 * told, as browsers do it, and unticked by the scripts if they forbid it. */
enum { EV_CHANGE };

static int page_event(window_t *w, int kind, node_t *target, int key)
{
    (void)key;
    web_t *b = W(w);
    if (b == NULL || b->page == NULL || kind != EV_CHANGE) {
        return 0;
    }
    web_event_t e;
    memset(&e, 0, sizeof(e));
    e.type   = WEV_CHANGE;
    e.target = target;
    e.field  = target;
    return web_script_event(b->page, &e);
}

/* Scripts: the key being handled, told the page once: 1 if they have it
 * (Enter in a field then sends its form only if they let it). */
static int tell_key(window_t *w, const gui_event_t *e)
{
    web_t *b = W(w);
    if (b->key_told < 0) {
        b->key_told = web_script_key(b->page, e->key, (int)e->mods) ? 1 : 0;
    }
    return b->key_told;
}

/* -- forms ----------------------------------------------------------------------------------------- */

enum { FK_NONE, FK_TEXT, FK_AREA, FK_CHECK, FK_RADIO, FK_SELECT, FK_SUBMIT, FK_BUTTON, FK_RESET, FK_FILE,
       FK_HIDDEN, FK_IMAGE };

static int field_kind(const node_t *n)
{
    if (n == NULL || n->type != NODE_ELEMENT) {
        return FK_NONE;
    }
    switch (n->tag) {
    case TAG_TEXTAREA: return FK_AREA;
    case TAG_SELECT: return FK_SELECT;
    case TAG_BUTTON: {
        const char *t = node_attr(n, "type");
        return t == NULL || eq_ci(t, "submit") ? FK_SUBMIT : eq_ci(t, "reset") ? FK_RESET : FK_BUTTON;
    }
    case TAG_INPUT: {
        const char *t = node_attr(n, "type");
        if (t == NULL || t[0] == '\0') {
            return FK_TEXT;
        }
        static const struct {
            const char *name;
            int         kind;
        } kinds[] = { { "checkbox", FK_CHECK }, { "radio", FK_RADIO }, { "submit", FK_SUBMIT }, { "image", FK_IMAGE },
                      { "button", FK_BUTTON }, { "reset", FK_RESET }, { "file", FK_FILE }, { "hidden", FK_HIDDEN } };
        for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
            if (eq_ci(t, kinds[i].name)) {
                return kinds[i].kind;
            }
        }
        return FK_TEXT; /* text, search, email, url, password, tel, number, and the dates */
    }
    default: return FK_NONE;
    }
}

static int text_kind(const node_t *n)
{
    const int k = field_kind(n);
    return k == FK_TEXT || k == FK_AREA || k == FK_FILE;
}

static int is_password(const node_t *n)
{
    return n->tag == TAG_INPUT && eq_ci(node_attr(n, "type"), "password");
}

static int disabled(const node_t *n)
{
    for (const node_t *a = n; a != NULL; a = a->parent) {
        if (node_attr(a, "disabled") != NULL && (a == n || a->tag == TAG_FIELDSET)) {
            return 1;
        }
    }
    return 0;
}

static int read_only(const node_t *n)
{
    return node_attr(n, "readonly") != NULL || disabled(n);
}

static int field_cap(const node_t *n)
{
    return field_kind(n) == FK_AREA ? AREA_CAP : FIELD_CAP;
}

/* What is typed in a field: its own buffer, from the page's value at first. */
static char *field_value(page_t *p, node_t *n)
{
    if (n->value == NULL) {
        const int cap = field_cap(n);
        n->value      = arena_alloc(&p->arena, (size_t)cap);
        if (n->value != NULL) {
            const char *v = node_attr(n, "value");
            if (n->tag == TAG_TEXTAREA) {
                v = n->first != NULL && n->first->text != NULL ? n->first->text : "";
                if (v[0] == '\n') {
                    v++; /* the line break straight after <textarea> is not part of it */
                } else if (v[0] == '\r' && v[1] == '\n') {
                    v += 2;
                }
            } else if (field_kind(n) == FK_FILE) {
                v = "";
            }
            ksnprintf(n->value, (size_t)cap, "%s", v != NULL ? v : "");
            /* \r\n as \n, for editing. */
            char *o = n->value;
            for (const char *s = n->value; *s != '\0'; s++) {
                if (!(*s == '\r' && s[1] == '\n')) {
                    *o++ = *s;
                }
            }
            *o = '\0';
        }
    }
    return n->value;
}

/* Checkboxes and radios: n->value set is the mark that it has been touched, and checked is then its state. */
static int is_checked(const node_t *n)
{
    return n->value != NULL ? n->checked : node_attr(n, "checked") != NULL;
}

static void set_checked(page_t *p, node_t *n, int on)
{
    if (n->value == NULL) {
        n->value = arena_alloc(&p->arena, 1);
    }
    n->checked = on;
}

/* The options of a select, through its optgroups, in order. */
static node_t *option_after(const node_t *sel, node_t *op)
{
    node_t *c = op == NULL ? sel->first : op->next;
    if (op != NULL && c == NULL && op->parent != sel && op->parent != NULL) {
        c = op->parent->next; /* out of an optgroup */
    }
    while (c != NULL) {
        if (c->tag == TAG_OPTION) {
            return c;
        }
        if (c->tag == TAG_OPTGROUP && c->first != NULL) {
            for (node_t *o = c->first; o != NULL; o = o->next) {
                if (o->tag == TAG_OPTION) {
                    return o;
                }
            }
        }
        c = c->next != NULL ? c->next : (c->parent != sel && c->parent != NULL ? c->parent->next : NULL);
    }
    return NULL;
}

static int option_disabled(const node_t *op)
{
    return node_attr(op, "disabled") != NULL || (op->parent != NULL && op->parent->tag == TAG_OPTGROUP && node_attr(op->parent, "disabled") != NULL);
}

static node_t *select_chosen(node_t *sel)
{
    node_t *first = NULL, *marked = NULL;
    int     guard = 0;
    for (node_t *op = option_after(sel, NULL); op != NULL && guard < 5000; op = option_after(sel, op), guard++) {
        if (sel->value != NULL && op->checked) {
            return op;
        }
        if (first == NULL && !option_disabled(op)) {
            first = op;
        }
        if (node_attr(op, "selected") != NULL) {
            marked = op; /* the last marked wins, as in a browser */
        }
    }
    return marked != NULL ? marked : first;
}

static void select_set(page_t *p, node_t *sel, node_t *pick)
{
    if (sel->value == NULL) {
        sel->value = arena_alloc(&p->arena, 1);
    }
    int guard = 0;
    for (node_t *op = option_after(sel, NULL); op != NULL && guard < 5000; op = option_after(sel, op), guard++) {
        op->checked = op == pick;
    }
}

/* The text in a node, its white space folded: an option's label, a button's. */
static void flat_text(const node_t *n, char *out, size_t cap)
{
    size_t o  = 0;
    int    sp = 1;
    const node_t *stack[32];
    int           depth = 0;
    for (const node_t *c = n->first; c != NULL || depth > 0;) {
        if (c == NULL) {
            c = stack[--depth]->next;
            continue;
        }
        if (c->type == NODE_TEXT) {
            for (const char *t = c->text; *t != '\0' && o + 1 < cap; t++) {
                const int space = *t == ' ' || *t == '\n' || *t == '\t' || *t == '\r';
                if (space) {
                    if (!sp) {
                        out[o++] = ' ';
                    }
                    sp = 1;
                } else {
                    out[o++] = *t;
                    sp       = 0;
                }
            }
        } else if (c->first != NULL && depth < 32 && c->tag != TAG_SCRIPT && c->tag != TAG_STYLE) {
            stack[depth++] = c;
            c              = c->first;
            continue;
        }
        c = c->next;
    }
    while (o > 0 && out[o - 1] == ' ') {
        o--;
    }
    out[o] = '\0';
}

static void option_label(const node_t *op, char *out, size_t cap)
{
    const char *l = node_attr(op, "label");
    if (l != NULL && l[0] != '\0') {
        ksnprintf(out, cap, "%s", l);
    } else {
        flat_text(op, out, cap);
    }
}

static const char *option_value(const node_t *op, char *buf, size_t cap)
{
    const char *v = node_attr(op, "value");
    if (v != NULL) {
        return v;
    }
    flat_text(op, buf, cap);
    return buf;
}

static node_t *find_id(node_t *n, const char *id, int depth)
{
    for (node_t *c = n->first; c != NULL && depth < 256; c = c->next) {
        if (c->type != NODE_ELEMENT) {
            continue;
        }
        const char *v = node_attr(c, "id");
        if (v != NULL && strcmp(v, id) == 0) {
            return c;
        }
        node_t *f = find_id(c, id, depth + 1);
        if (f != NULL) {
            return f;
        }
    }
    return NULL;
}

/* A control's form: the one its form="" names, or the one it is in. */
static node_t *form_of(page_t *p, node_t *n)
{
    if (n == NULL) {
        return NULL;
    }
    const char *fid = node_attr(n, "form");
    if (fid != NULL && n->tag != TAG_FORM && p->doc.root != NULL) {
        node_t *f = find_id(p->doc.root, fid, 0);
        if (f != NULL && f->tag == TAG_FORM) {
            return f;
        }
    }
    for (node_t *a = n; a != NULL; a = a->parent) {
        if (a->tag == TAG_FORM) {
            return a;
        }
    }
    return NULL;
}

static int is_control(const node_t *n)
{
    return n->tag == TAG_INPUT || n->tag == TAG_SELECT || n->tag == TAG_TEXTAREA || n->tag == TAG_BUTTON;
}

/* Each control of form, in the order of the document. */
typedef void (*control_fn)(page_t *p, node_t *n, void *ctx);

static void each_control(page_t *p, node_t *n, node_t *form, control_fn fn, void *ctx, int depth)
{
    for (node_t *c = n->first; c != NULL && depth < 256; c = c->next) {
        if (c->type != NODE_ELEMENT) {
            continue;
        }
        if (is_control(c) && form_of(p, c) == form) {
            fn(p, c, ctx);
        }
        if (c->tag != TAG_SELECT && c->tag != TAG_TEXTAREA) {
            each_control(p, c, form, fn, ctx, depth + 1);
        }
    }
}

static void first_submit_fn(page_t *p, node_t *n, void *ctx)
{
    node_t **out = ctx;
    (void)p;
    const int k = field_kind(n);
    if (*out == NULL && (k == FK_SUBMIT || k == FK_IMAGE)) {
        *out = n;
    }
}

static void reset_fn(page_t *p, node_t *n, void *ctx)
{
    (void)p, (void)ctx;
    n->value   = NULL;
    n->checked = 0;
    if (n->tag == TAG_SELECT) {
        int guard = 0;
        for (node_t *op = option_after(n, NULL); op != NULL && guard < 5000; op = option_after(n, op), guard++) {
            op->checked = 0;
        }
    }
}

/* A required field left empty: the first, or NULL. */
static void required_fn(page_t *p, node_t *n, void *ctx)
{
    node_t **out = ctx;
    if (*out != NULL || node_attr(n, "required") == NULL || disabled(n)) {
        return;
    }
    const int k = field_kind(n);
    if (k == FK_TEXT || k == FK_AREA || k == FK_FILE) {
        const char *v = n->value != NULL ? n->value : k == FK_AREA ? NULL : node_attr(n, "value");
        if (k == FK_AREA && n->value == NULL) {
            v = field_value(p, n);
        }
        if (v == NULL || v[0] == '\0') {
            *out = n;
        }
    } else if (k == FK_CHECK && !is_checked(n)) {
        *out = n;
    } else if (k == FK_SELECT) {
        char    buf[64];
        node_t *op = select_chosen(n);
        if (op == NULL || option_value(op, buf, sizeof(buf))[0] == '\0') {
            *out = n;
        }
    }
}

/* -- a form's data -- */

typedef struct {
    char   *s;
    size_t  n, cap;
    int     failed, count;
    int     multipart, plain;
    char    boundary[48];
    node_t *submitter;
} fdata_t;

static void fd_put(fdata_t *d, const void *s, size_t n)
{
    if (d->failed) {
        return;
    }
    if (d->n + n + 1 > d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 4096;
        while (cap < d->n + n + 1) {
            cap *= 2;
        }
        char *ns = cap <= (64u << 20) ? kmalloc(cap) : NULL;
        if (ns == NULL) {
            d->failed = 1;
            return;
        }
        memcpy(ns, d->s, d->n);
        kfree(d->s);
        d->s   = ns;
        d->cap = cap;
    }
    memcpy(d->s + d->n, s, n);
    d->n += n;
    d->s[d->n] = '\0';
}

static void fd_str(fdata_t *d, const char *s)
{
    fd_put(d, s, strlen(s));
}

/* application/x-www-form-urlencoded, line breaks as CRLF. */
static void fd_encode(fdata_t *d, const char *s, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        const uint8_t c = (uint8_t)s[i];
        char          e[6];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '*') {
            fd_put(d, &s[i], 1);
        } else if (c == ' ') {
            fd_put(d, "+", 1);
        } else if (c == '\n' && (i == 0 || s[i - 1] != '\r')) {
            fd_put(d, "%0D%0A", 6);
        } else {
            e[0] = '%', e[1] = hex[c >> 4], e[2] = hex[c & 15];
            fd_put(d, e, 3);
        }
    }
}

static void fd_entry(fdata_t *d, const char *name, const char *value, size_t vlen, const char *filename, const char *ftype)
{
    if (d->multipart) {
        fd_str(d, "--");
        fd_str(d, d->boundary);
        fd_str(d, "\r\nContent-Disposition: form-data; name=\"");
        for (const char *c = name; *c != '\0'; c++) {
            fd_put(d, *c == '"' ? "%22" : *c == '\n' ? "%0A" : c, *c == '"' || *c == '\n' ? 3 : 1);
        }
        fd_str(d, "\"");
        if (filename != NULL) {
            fd_str(d, "; filename=\"");
            for (const char *c = filename; *c != '\0'; c++) {
                fd_put(d, *c == '"' ? "%22" : c, *c == '"' ? 3 : 1);
            }
            fd_str(d, "\"\r\nContent-Type: ");
            fd_str(d, ftype != NULL ? ftype : "application/octet-stream");
        }
        fd_str(d, "\r\n\r\n");
        fd_put(d, value, vlen);
        fd_str(d, "\r\n");
    } else if (d->plain) {
        fd_str(d, name);
        fd_str(d, "=");
        fd_put(d, value, vlen);
        fd_str(d, "\r\n");
    } else {
        if (d->count > 0) {
            fd_put(d, "&", 1);
        }
        fd_encode(d, name, strlen(name));
        fd_put(d, "=", 1);
        fd_encode(d, value, vlen);
    }
    d->count++;
}

static const char *type_of_file(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL) {
        return "application/octet-stream";
    }
    static const struct {
        const char *ext, *type;
    } t[] = { { ".txt", "text/plain" }, { ".html", "text/html" }, { ".png", "image/png" }, { ".jpg", "image/jpeg" },
              { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" }, { ".pdf", "application/pdf" },
              { ".zip", "application/zip" }, { ".json", "application/json" }, { ".csv", "text/csv" } };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if (eq_ci(dot, t[i].ext)) {
            return t[i].type;
        }
    }
    return "application/octet-stream";
}

static void entry_fn(page_t *p, node_t *n, void *ctx)
{
    fdata_t    *d    = ctx;
    const char *name = node_attr(n, "name");
    const int   k    = field_kind(n);
    char        buf[512];
    if (disabled(n)) {
        return;
    }
    if (k == FK_IMAGE && n == d->submitter) {
        char nx[200];
        const char *base = name != NULL && name[0] != '\0' ? name : NULL;
        ksnprintf(nx, sizeof(nx), base != NULL ? "%s.x" : "x", base);
        fd_entry(d, nx, "0", 1, NULL, NULL);
        ksnprintf(nx, sizeof(nx), base != NULL ? "%s.y" : "y", base);
        fd_entry(d, nx, "0", 1, NULL, NULL);
        return;
    }
    if (name == NULL || name[0] == '\0') {
        return;
    }
    switch (k) {
    case FK_TEXT:
    case FK_AREA: {
        const char *v = field_value(p, n);
        if (v != NULL) {
            fd_entry(d, name, v, strlen(v), NULL, NULL);
        }
        break;
    }
    case FK_HIDDEN: {
        const char *v = eq_ci(name, "_charset_") ? "UTF-8" : node_attr(n, "value");
        v             = v != NULL ? v : "";
        fd_entry(d, name, v, strlen(v), NULL, NULL);
        break;
    }
    case FK_CHECK:
    case FK_RADIO:
        if (is_checked(n)) {
            const char *v = node_attr(n, "value");
            v             = v != NULL ? v : "on";
            fd_entry(d, name, v, strlen(v), NULL, NULL);
        }
        break;
    case FK_SELECT: {
        node_t *op = select_chosen(n);
        if (op != NULL && !option_disabled(op)) {
            const char *v = option_value(op, buf, sizeof(buf));
            fd_entry(d, name, v, strlen(v), NULL, NULL);
        }
        break;
    }
    case FK_SUBMIT:
        if (n == d->submitter) {
            const char *v = node_attr(n, "value");
            v             = v != NULL ? v : "";
            fd_entry(d, name, v, strlen(v), NULL, NULL);
        }
        break;
    case FK_FILE: {
        const char *path = n->value != NULL ? n->value : "";
        char        abs[VFS_PATH_MAX];
        ksnprintf(abs, sizeof(abs), "%s%s", path[0] == '~' ? NYSH_HOME : "", path[0] == '~' ? path + 1 : path);
        const char *slash = strrchr(abs, '/');
        const char *base  = slash != NULL ? slash + 1 : abs;
        if (d->multipart) {
            char    *data = NULL;
            uint64_t len  = 0;
            if (abs[0] != '\0' && vfs_read_file(abs, NULL, &data, &len) == VFS_OK) {
                fd_entry(d, name, data, (size_t)len, base, type_of_file(base));
            } else {
                fd_entry(d, name, "", 0, "", "application/octet-stream");
            }
            kfree(data);
        } else {
            fd_entry(d, name, base, strlen(base), NULL, NULL);
        }
        break;
    }
    default: break;
    }
}

/* Whether the form goes: a page with scripts has had its say already - its
 * submit handlers ran before it asked for the form to be sent. */
static int form_may_submit(window_t *w, node_t *form, node_t *submitter)
{
    (void)w, (void)form, (void)submitter;
    return 1;
}

static void focus_field(window_t *w, node_t *n);
static void scroll_into_view(window_t *w, node_t *n);

/* A form sent. from is what sent it: a submit button pressed, or a field
 * Enter was pressed in - and then the form's first submit button counts as
 * pressed, as browsers do it. The one place a form leaves the page. */
static void submit(window_t *w, node_t *from)
{
    web_t  *b = W(w);
    page_t *p = b->page;
    if (p == NULL || from == NULL) {
        return;
    }
    node_t *form = from->tag == TAG_FORM ? from : form_of(p, from);
    if (form == NULL) {
        return;
    }
    node_t   *submitter = NULL;
    const int k         = field_kind(from);
    if (k == FK_SUBMIT || k == FK_IMAGE) {
        submitter = from;
    } else {
        each_control(p, p->doc.root, form, first_submit_fn, &submitter, 0);
        if (submitter != NULL && disabled(submitter)) {
            return; /* the default button is off: Enter sends nothing */
        }
    }
    /* Fields that must be filled in, unless the form or button says not to check. */
    if (node_attr(form, "novalidate") == NULL && (submitter == NULL || node_attr(submitter, "formnovalidate") == NULL)) {
        node_t *empty = NULL;
        each_control(p, p->doc.root, form, required_fn, &empty, 0);
        if (empty != NULL) {
            if (text_kind(empty)) {
                focus_field(w, empty);
            } else {
                p->focus = empty;
            }
            scroll_into_view(w, empty);
            notice(b, "Fill in this field first: the form needs it.");
            gui_redraw(w);
            return;
        }
    }
    if (!form_may_submit(w, form, submitter)) {
        return;
    }
    const char *action = submitter != NULL && node_attr(submitter, "formaction") != NULL ? node_attr(submitter, "formaction") : node_attr(form, "action");
    const char *method = submitter != NULL && node_attr(submitter, "formmethod") != NULL ? node_attr(submitter, "formmethod") : node_attr(form, "method");
    const char *enc    = submitter != NULL && node_attr(submitter, "formenctype") != NULL ? node_attr(submitter, "formenctype") : node_attr(form, "enctype");
    const char *target = submitter != NULL && node_attr(submitter, "formtarget") != NULL ? node_attr(submitter, "formtarget") : node_attr(form, "target");
    char        url[URL_MAX], to[URL_MAX];
    if (action == NULL || action[0] == '\0' || !web_resolve(p->doc.base, action, to, sizeof(to))) {
        ksnprintf(to, sizeof(to), "%s", b->url);
    }
    const int post = method != NULL && eq_ci(method, "post");
    fdata_t   d    = { 0 };
    d.submitter    = submitter;
    d.multipart    = post && enc != NULL && eq_ci(enc, "multipart/form-data");
    d.plain        = post && enc != NULL && eq_ci(enc, "text/plain");
    if (d.multipart) {
        ksnprintf(d.boundary, sizeof(d.boundary), "----nyrfFormBoundary%llx", (unsigned long long)timer_now_ns());
    }
    each_control(p, p->doc.root, form, entry_fn, &d, 0);
    if (d.multipart) {
        fd_str(&d, "--");
        fd_str(&d, d.boundary);
        fd_str(&d, "--\r\n");
    }
    if (d.failed) {
        kfree(d.s);
        notice(b, "The form is too big to send.");
        return;
    }
    char site[URL_MAX];
    ksnprintf(site, sizeof(site), "%s", b->url);
    go_t g = { .site = site };
    char ctype[100];
    if (post) {
        if (d.multipart) {
            ksnprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", d.boundary);
        } else {
            ksnprintf(ctype, sizeof(ctype), "%s", d.plain ? "text/plain" : "application/x-www-form-urlencoded");
        }
        g.url      = to;
        g.method   = "POST";
        g.body     = d.s != NULL ? d.s : "";
        g.body_len = d.n;
        g.ctype    = ctype;
    } else {
        char *q = strchr(to, '?');
        if (q != NULL) {
            *q = '\0';
        }
        q = strchr(to, '#');
        if (q != NULL) {
            *q = '\0';
        }
        ksnprintf(url, sizeof(url), "%s?%s", to, d.s != NULL ? d.s : "");
        g.url = url;
    }
    if (target != NULL && eq_ci(target, "_blank")) {
        tab_open_go(w, &g, 1);
    } else {
        navigate_ex(w, &g, 1);
    }
    kfree(d.s);
}

/* -- the find bar, the address bar and fields: one way of editing a line ------------------------- */

typedef struct {
    char *s;
    int   cap;
    int  *caret, *anchor;
    int   multiline, ro, secret;
    int   maxchars; /* 0: no limit */
} edit_t;

static int utf8_back(const char *s, int i)
{
    if (i <= 0) {
        return 0;
    }
    i--;
    while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80) {
        i--;
    }
    return i;
}

static int utf8_next(const char *s, int i, int len)
{
    if (i >= len) {
        return len;
    }
    i++;
    while (i < len && ((uint8_t)s[i] & 0xC0) == 0x80) {
        i++;
    }
    return i;
}

static int chars_in(const char *s, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) {
        c += ((uint8_t)s[i] & 0xC0) != 0x80;
    }
    return c;
}

static int word_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (uint8_t)c >= 0x80;
}

static void edit_delete(edit_t *e, int from, int to)
{
    const int len = (int)strlen(e->s);
    if (from < to && to <= len) {
        memmove(e->s + from, e->s + to, (size_t)(len - to + 1));
    }
    *e->caret = *e->anchor = from;
}

static int edit_has_sel(const edit_t *e)
{
    return *e->caret != *e->anchor;
}

static void edit_sel(const edit_t *e, int *a, int *b)
{
    *a = *e->caret < *e->anchor ? *e->caret : *e->anchor;
    *b = *e->caret < *e->anchor ? *e->anchor : *e->caret;
}

static void edit_insert(edit_t *e, const char *t, int n)
{
    if (edit_has_sel(e)) {
        int a, b;
        edit_sel(e, &a, &b);
        edit_delete(e, a, b);
    }
    int len = (int)strlen(e->s);
    if (e->maxchars > 0) {
        const int room = e->maxchars - chars_in(e->s, len);
        int       k = 0, c = 0;
        while (k < n && c < room) {
            k = utf8_next(t, k, n);
            c++;
        }
        n = room <= 0 ? 0 : k;
    }
    if (len + n + 1 > e->cap) {
        n = e->cap - len - 1;
        while (n > 0 && ((uint8_t)t[n] & 0xC0) == 0x80) {
            n--; /* never half a character */
        }
    }
    if (n <= 0) {
        return;
    }
    memmove(e->s + *e->caret + n, e->s + *e->caret, (size_t)(len - *e->caret + 1));
    memcpy(e->s + *e->caret, t, (size_t)n);
    *e->caret += n;
    *e->anchor = *e->caret;
}

static void edit_copy(const edit_t *e)
{
    if (!edit_has_sel(e) || e->secret) {
        return;
    }
    int a, b;
    edit_sel(e, &a, &b);
    nysh_set_clipboard(e->s + a, (size_t)(b - a));
}

/* A key into the line: 1 if it was the line's, and *changed if the text changed. */
static int edit_key(edit_t *e, const gui_event_t *ev, int *changed)
{
    const int k = ev->key, shift = (ev->mods & MOD_SHIFT) != 0;
    const int len = (int)strlen(e->s);
    *changed      = 0;
    *e->caret     = *e->caret < 0 ? 0 : *e->caret > len ? len : *e->caret;
    *e->anchor    = *e->anchor < 0 ? 0 : *e->anchor > len ? len : *e->anchor;
    int a, b;
    edit_sel(e, &a, &b);
    switch (k) {
    case 0x01: /* Ctrl+A */
        *e->anchor = 0;
        *e->caret  = len;
        return 1;
    case 0x03: edit_copy(e); return 1; /* Ctrl+C */
    case 0x18:                         /* Ctrl+X */
        if (!e->ro && edit_has_sel(e) && !e->secret) {
            edit_copy(e);
            edit_delete(e, a, b);
            *changed = 1;
        }
        return 1;
    case 0x16: { /* Ctrl+V */
        size_t      n;
        const char *clip = nysh_clipboard(&n);
        if (e->ro || clip == NULL || n == 0) {
            return 1;
        }
        char *t = kmalloc(n + 1);
        if (t == NULL) {
            return 1;
        }
        int o = 0;
        for (size_t i = 0; i < n; i++) {
            const char c = clip[i];
            if (c == '\r') {
                continue;
            }
            t[o++] = c == '\n' && !e->multiline ? ' ' : c == '\t' && !e->multiline ? ' ' : c;
        }
        edit_insert(e, t, o);
        kfree(t);
        *changed = 1;
        return 1;
    }
    case '\b':
        if (e->ro) {
            return 1;
        }
        if (edit_has_sel(e)) {
            edit_delete(e, a, b);
        } else if (*e->caret > 0) {
            edit_delete(e, utf8_back(e->s, *e->caret), *e->caret);
        }
        *changed = 1;
        return 1;
    case KEY_DELETE:
    case KEY_CTRL_DELETE:
        if (e->ro) {
            return 1;
        }
        if (edit_has_sel(e)) {
            edit_delete(e, a, b);
        } else if (*e->caret < len) {
            edit_delete(e, *e->caret, utf8_next(e->s, *e->caret, len));
        }
        *changed = 1;
        return 1;
    case KEY_LEFT:
    case KEY_RIGHT:
    case KEY_CTRL_LEFT:
    case KEY_CTRL_RIGHT: {
        const int right = k == KEY_RIGHT || k == KEY_CTRL_RIGHT;
        int       c     = *e->caret;
        if (edit_has_sel(e) && !shift && (k == KEY_LEFT || k == KEY_RIGHT)) {
            c = right ? b : a;
        } else if (k == KEY_LEFT || k == KEY_RIGHT) {
            c = right ? utf8_next(e->s, c, len) : utf8_back(e->s, c);
        } else if (right) {
            while (c < len && !word_char(e->s[c])) {
                c++;
            }
            while (c < len && word_char(e->s[c])) {
                c++;
            }
        } else {
            while (c > 0 && !word_char(e->s[c - 1])) {
                c--;
            }
            while (c > 0 && word_char(e->s[c - 1])) {
                c--;
            }
        }
        *e->caret = c;
        if (!shift) {
            *e->anchor = c;
        }
        return 1;
    }
    case KEY_HOME:
    case KEY_END: {
        int c = *e->caret;
        if (e->multiline) {
            if (k == KEY_HOME) {
                while (c > 0 && e->s[c - 1] != '\n') {
                    c--;
                }
            } else {
                while (c < len && e->s[c] != '\n') {
                    c++;
                }
            }
        } else {
            c = k == KEY_HOME ? 0 : len;
        }
        *e->caret = c;
        if (!shift) {
            *e->anchor = c;
        }
        return 1;
    }
    default: break;
    }
    if (k == '\n' && e->multiline) {
        if (!e->ro) {
            edit_insert(e, "\n", 1);
            *changed = 1;
        }
        return 1;
    }
    if (k >= 32 && k < 0x100 && k != 0x7F) {
        if (!e->ro) {
            char t[2];
            int  n = 0;
            if (k < 0x80) {
                t[n++] = (char)k;
            } else {
                t[n++] = (char)(0xC0 | (k >> 6));
                t[n++] = (char)(0x80 | (k & 0x3F));
            }
            edit_insert(e, t, n);
            *changed = 1;
        }
        return 1;
    }
    return 0;
}

/* -- fields: drawing and the caret ---------------------------------------------------------------- */

static face_t *face_of(int font)
{
    return font == FONT_BOLD ? face_bold : font == FONT_LIGHT ? face_light : face_regular;
}

static uint32_t argb(uint32_t c)
{
    const uint32_t a = c >> 24;
    return a == 255 ? GFX_RGB(c & 0xFFFFFF) : gfx_rgba(c & 0xFFFFFF, a);
}

static int field_font(const item_t *it)
{
    const int s = it->size * 14 / 16;
    return s < 11 ? 11 : s > 30 ? 30 : s;
}

/* What a field shows: its text, or a dot for every character of a password. */
static const char *shown_text(const node_t *n, const char *v, char *buf, size_t cap)
{
    if (!is_password(n)) {
        return v;
    }
    size_t o = 0;
    for (const char *s = v; *s != '\0' && o + 4 < cap; s++) {
        if (((uint8_t)*s & 0xC0) != 0x80) {
            memcpy(buf + o, "\xE2\x80\xA2", 3), o += 3;
        }
    }
    buf[o] = '\0';
    return buf;
}

/* A byte of the value as a byte of what is shown. */
static int shown_at(const node_t *n, const char *v, int at)
{
    return is_password(n) ? chars_in(v, at) * 3 : at;
}

static int value_at(const node_t *n, const char *v, int shown)
{
    if (!is_password(n)) {
        return shown;
    }
    int chars = shown / 3, i = 0;
    const int len = (int)strlen(v);
    while (chars > 0 && i < len) {
        i = utf8_next(v, i, len);
        chars--;
    }
    return i;
}

/* Where in s (n bytes) x pixels falls: the nearer edge of the character there. */
static int fit_at(face_t *f, int size, const char *s, int n, int x)
{
    if (x <= 0 || n <= 0) {
        return 0;
    }
    int prev = 0, i = 0;
    while (i < n) {
        const int next = utf8_next(s, i, n);
        const int w    = text_width_n(f, size, s, next, 0);
        if (w >= x) {
            return x - prev < w - x ? i : next;
        }
        prev = w;
        i    = next;
    }
    return n;
}

/* A textarea's lines as they wrap to width: where each begins. */
#define LINES_MAX 4096
static int wrap_lines(const char *v, int fs, int width, int *starts, int max)
{
    const int len = (int)strlen(v);
    int       n   = 0;
    starts[n++]   = 0;
    int line = 0;
    for (int i = 0; i < len && n < max;) {
        if (v[i] == '\n') {
            starts[n++] = i + 1;
            line        = i + 1;
            i++;
            continue;
        }
        /* The next word, and whether it still fits on this line. */
        int j = i;
        while (j < len && v[j] != ' ' && v[j] != '\n') {
            j++;
        }
        while (j < len && v[j] == ' ') {
            j++;
        }
        if (text_width_n(face_regular, fs, v + line, j - line, 0) > width && i > line) {
            starts[n++] = i;
            line        = i;
            continue;
        }
        if (text_width_n(face_regular, fs, v + line, j - line, 0) > width) {
            /* A word wider than the whole line: cut where it fits. */
            int cut = line + fit_at(face_regular, fs, v + line, j - line, width);
            cut     = cut <= line ? utf8_next(v, line, len) : cut;
            if (cut < j) {
                starts[n++] = cut;
                line        = cut;
                i           = cut;
                continue;
            }
        }
        i = j;
    }
    return n;
}

static int line_of(const int *starts, int n, int at)
{
    int k = 0;
    while (k + 1 < n && starts[k + 1] <= at) {
        k++;
    }
    return k;
}

static int area_line_h(int fs)
{
    return fs + 6;
}

static int item_of_field(const page_t *p, const node_t *n)
{
    for (int i = 0; i < p->nitems; i++) {
        if (p->items[i].kind == IT_FIELD && p->items[i].field == n) {
            return i;
        }
    }
    return -1;
}

/* The focused field's text scrolled so the caret is in view. */
static void keep_caret(web_t *b)
{
    page_t *p = b->page;
    if (p == NULL || p->focus == NULL || !text_kind(p->focus)) {
        return;
    }
    const int i = item_of_field(p, p->focus);
    if (i < 0) {
        return;
    }
    const item_t *it = &p->items[i];
    const int     fs = field_font(it);
    const char   *v  = field_value(p, p->focus);
    if (v == NULL) {
        return;
    }
    if (field_kind(p->focus) == FK_AREA) {
        int *starts = kmalloc(sizeof(int) * LINES_MAX);
        if (starts == NULL) {
            return;
        }
        const int n   = wrap_lines(v, fs, it->w - 20, starts, LINES_MAX);
        const int ln  = line_of(starts, n, b->caret);
        const int lh  = area_line_h(fs), view = it->h - 12;
        if (ln * lh < b->fsy) {
            b->fsy = ln * lh;
        } else if ((ln + 1) * lh > b->fsy + view) {
            b->fsy = (ln + 1) * lh - view;
        }
        kfree(starts);
        return;
    }
    char        buf[FIELD_CAP * 3 / 2];
    const char *t    = shown_text(p->focus, v, buf, sizeof(buf));
    const int   cx   = text_width_n(face_regular, fs, t, shown_at(p->focus, v, b->caret), 0);
    const int   room = it->w - 18;
    if (cx - b->fsx > room) {
        b->fsx = cx - room;
    } else if (cx < b->fsx) {
        b->fsx = cx;
    }
    b->fsx = b->fsx < 0 ? 0 : b->fsx;
}

/* The caret's place for a point in a field (x, y in the field's box). */
static int field_point(page_t *p, node_t *n, const item_t *it, int x, int y, const web_t *b)
{
    const int   fs = field_font(it);
    const char *v  = field_value(p, n);
    if (v == NULL) {
        return 0;
    }
    if (field_kind(n) == FK_AREA) {
        int *starts = kmalloc(sizeof(int) * LINES_MAX);
        if (starts == NULL) {
            return 0;
        }
        const int lines = wrap_lines(v, fs, it->w - 20, starts, LINES_MAX);
        int       ln    = (y - 6 + b->fsy) / area_line_h(fs);
        ln              = ln < 0 ? 0 : ln >= lines ? lines - 1 : ln;
        int end         = ln + 1 < lines ? starts[ln + 1] : (int)strlen(v);
        if (end > starts[ln] && v[end - 1] == '\n') {
            end--;
        }
        const int at = starts[ln] + fit_at(face_regular, fs, v + starts[ln], end - starts[ln], x - 10);
        kfree(starts);
        return at;
    }
    char        buf[FIELD_CAP * 3 / 2];
    const char *t = shown_text(n, v, buf, sizeof(buf));
    return value_at(n, v, fit_at(face_regular, fs, t, (int)strlen(t), x - 9 + (p->focus == n ? b->fsx : 0)));
}

/* Up and down in a textarea, keeping to the same place across. */
static void area_updown(page_t *p, web_t *b, int down, int shift)
{
    const int i = item_of_field(p, p->focus);
    if (i < 0) {
        return;
    }
    const item_t *it = &p->items[i];
    const int     fs = field_font(it);
    const char   *v  = field_value(p, p->focus);
    int          *starts = kmalloc(sizeof(int) * LINES_MAX);
    if (v == NULL || starts == NULL) {
        kfree(starts);
        return;
    }
    const int n  = wrap_lines(v, fs, it->w - 20, starts, LINES_MAX);
    const int ln = line_of(starts, n, b->caret);
    const int x  = text_width_n(face_regular, fs, v + starts[ln], b->caret - starts[ln], 0);
    const int to = down ? ln + 1 : ln - 1;
    if (to < 0) {
        b->caret = 0;
    } else if (to >= n) {
        b->caret = (int)strlen(v);
    } else {
        int end = to + 1 < n ? starts[to + 1] : (int)strlen(v);
        if (end > starts[to] && v[end - 1] == '\n') {
            end--;
        }
        b->caret = starts[to] + fit_at(face_regular, fs, v + starts[to], end - starts[to], x);
    }
    if (!shift) {
        b->anchor = b->caret;
    }
    kfree(starts);
}

static void focus_field(window_t *w, node_t *n)
{
    web_t  *b = W(w);
    page_t *p = b->page;
    if (p == NULL) {
        return;
    }
    p->focus = n;
    b->fsx = b->fsy = 0;
    b->caret = b->anchor = 0;
    if (n != NULL && text_kind(n)) {
        const char *v = field_value(p, n);
        b->caret = b->anchor = v != NULL ? (int)strlen(v) : 0;
        keep_caret(b);
    }
    b->addr_focus      = 0;
    BW(w)->find_typing = 0;
    BW(w)->nsugg       = 0;
}

/* A field's value changed. Scripts: their input events for typing and
 * their change for a box come from the keys and clicks told them; a
 * <select>'s new choice is told here. */
static void field_changed(window_t *w, node_t *n, int committed)
{
    if (committed && n != NULL && n->tag == TAG_SELECT) {
        page_event(w, EV_CHANGE, n, 0);
    }
}

static void draw_field(canvas_t *c, web_t *b, page_t *p, const item_t *it, int x, int y)
{
    node_t   *n       = it->field;
    const int kind    = field_kind(n);
    const int focused = p->focus == n;
    const int off     = disabled(n);
    const int fs      = field_font(it);
    if (kind == FK_CHECK || kind == FK_RADIO) {
        const int on = is_checked(n);
        const int sz = it->w < it->h ? it->w : it->h;
        const int r  = kind == FK_RADIO ? sz / 2 : sz / 4;
        gfx_rrect(c, x, y, sz, sz, r, GFX_RGB(on ? ui_accent : 0xFFFFFF));
        gfx_rrect_stroke(c, x, y, sz, sz, r, GFX_RGB(on ? ui_accent : 0xA9AEBA));
        if (on && kind == FK_CHECK) {
            ui_glyph(c, GLYPH_CHECK, x + sz / 2, y + sz / 2, sz * 10 / 16, GFX_RGB(0xFFFFFF));
        } else if (on) {
            gfx_circle(c, FX(x) + FX(sz) / 2, FX(y) + FX(sz) / 2, FX(sz) / 5, GFX_RGB(0xFFFFFF));
        }
        if (focused) {
            gfx_rrect_stroke(c, x - 2, y - 2, sz + 4, sz + 4, r + 2, gfx_rgba(ui_accent, 120));
        }
        return;
    }
    char label[256];
    label[0] = '\0';
    if (kind == FK_SUBMIT || kind == FK_BUTTON || kind == FK_RESET || kind == FK_IMAGE) {
        const int down = b->pressed_field == n;
        gfx_rrect_gradient(c, x, y, it->w, it->h, 8, GFX_RGB(down ? 0xE6E8EE : 0xFFFFFF), GFX_RGB(down ? 0xDCDFE6 : 0xEEF0F4));
        gfx_rrect_stroke(c, x, y, it->w, it->h, 8, GFX_RGB(focused ? ui_accent : 0xC3C7D0));
        if (n->tag == TAG_BUTTON) {
            flat_text(n, label, sizeof(label));
        } else {
            const char *v = node_attr(n, "value");
            ksnprintf(label, sizeof(label), "%s", v != NULL ? v : kind == FK_RESET ? "Reset" : kind == FK_IMAGE ? (node_attr(n, "alt") != NULL ? node_attr(n, "alt") : "Submit") : kind == FK_BUTTON ? "" : "Submit");
        }
        canvas_t inner = canvas_sub(c, x + 4, y, it->w - 8, it->h);
        const int tw   = text_width(face_bold, fs, label);
        text_draw_ex(&inner, face_bold, fs, tw < it->w - 8 ? (it->w - 8 - tw) / 2 : 0, it->h / 2 + fs * 5 / 14,
                     GFX_RGB(off ? 0xA0A4AE : 0x22252E), label, 0, it->w - 8);
        return;
    }
    gfx_rrect(c, x, y, it->w, it->h, 8, GFX_RGB(off ? 0xF3F4F7 : 0xFFFFFF));
    gfx_rrect_stroke(c, x, y, it->w, it->h, 8, GFX_RGB(focused ? ui_accent : 0xC3C7D0));
    if (focused) {
        gfx_rrect_stroke(c, x - 1, y - 1, it->w + 2, it->h + 2, 9, gfx_rgba(ui_accent, 90));
    }
    const int base = it->h / 2 + fs * 5 / 14;
    if (kind == FK_SELECT) {
        canvas_t inner = canvas_sub(c, x + 9, y, it->w - 34, it->h);
        node_t  *op    = select_chosen(n);
        if (op != NULL) {
            option_label(op, label, sizeof(label));
        }
        text_draw_ex(&inner, face_regular, fs, 0, base, GFX_RGB(off ? 0xA0A4AE : 0x22252E), label, 0, it->w - 34);
        ui_glyph(c, GLYPH_CHEVRON, x + it->w - 14, y + it->h / 2, 10, GFX_RGB(0x6C7180));
        return;
    }
    char       *v           = field_value(p, n);
    const char *placeholder = node_attr(n, "placeholder");
    if (v == NULL) {
        return;
    }
    if (kind == FK_FILE && v[0] == '\0' && placeholder == NULL) {
        placeholder = "A file's path: ~/notes.txt";
    }
    int sa = b->caret < b->anchor ? b->caret : b->anchor, sb = b->caret < b->anchor ? b->anchor : b->caret;
    if (!focused) {
        sa = sb = 0;
    }
    if (kind == FK_AREA) {
        canvas_t  inner  = canvas_sub(c, x + 2, y + 2, it->w - 4, it->h - 4);
        int      *starts = kmalloc(sizeof(int) * LINES_MAX);
        if (starts == NULL) {
            return;
        }
        const int lines = wrap_lines(v, fs, it->w - 20, starts, LINES_MAX);
        const int lh    = area_line_h(fs);
        const int len   = (int)strlen(v);
        const int sy    = focused ? b->fsy : 0;
        if (len == 0 && placeholder != NULL) {
            text_draw_ex(&inner, face_regular, fs, 8, 4 + lh - 6, GFX_RGB(0x9AA0AD), placeholder, 0, it->w - 20);
        }
        for (int k = 0; k < lines; k++) {
            const int ly = 4 + k * lh - sy;
            if (ly + lh < 0 || ly > it->h) {
                continue;
            }
            int end = k + 1 < lines ? starts[k + 1] : len;
            int vis = end;
            if (vis > starts[k] && v[vis - 1] == '\n') {
                vis--;
            }
            /* The selection on this line. */
            if (sa < sb && sb > starts[k] && sa < end) {
                const int from = sa > starts[k] ? sa : starts[k], to = sb < vis ? sb : vis;
                const int x0   = text_width_n(face_regular, fs, v + starts[k], from - starts[k], 0);
                const int x1   = text_width_n(face_regular, fs, v + starts[k], to - starts[k], 0) + (sb > vis ? 6 : 0);
                gfx_fill(&inner, 8 + x0, ly, x1 - x0, lh, gfx_rgba(ui_accent, 70));
            }
            char line[1024];
            const int ln = vis - starts[k] < (int)sizeof(line) - 1 ? vis - starts[k] : (int)sizeof(line) - 1;
            memcpy(line, v + starts[k], (size_t)ln);
            line[ln] = '\0';
            text_draw(&inner, face_regular, fs, 8, ly + lh - 6, GFX_RGB(off ? 0xA0A4AE : 0x22252E), line);
            if (focused && b->caret >= starts[k] && (b->caret < end || (k + 1 == lines)) &&
                line_of(starts, lines, b->caret) == k) {
                const int cx = text_width_n(face_regular, fs, v + starts[k], b->caret - starts[k], 0);
                gfx_fill(&inner, 8 + cx, ly + 2, 2, lh - 3, GFX_RGB(ui_accent));
            }
        }
        kfree(starts);
        return;
    }
    char        buf[FIELD_CAP * 3 / 2];
    const char *t     = shown_text(n, v, buf, sizeof(buf));
    canvas_t    inner = canvas_sub(c, x + 9, y, it->w - 18, it->h);
    const int   sx    = focused ? b->fsx : 0;
    if (t[0] != '\0') {
        if (sa < sb) {
            const int x0 = text_width_n(face_regular, fs, t, shown_at(n, v, sa), 0);
            const int x1 = text_width_n(face_regular, fs, t, shown_at(n, v, sb), 0);
            gfx_fill(&inner, x0 - sx, 6, x1 - x0, it->h - 12, gfx_rgba(ui_accent, 70));
        }
        text_draw(&inner, face_regular, fs, -sx, base, GFX_RGB(off ? 0xA0A4AE : 0x22252E), t);
    } else if (placeholder != NULL) {
        text_draw_ex(&inner, face_regular, fs, 0, base, GFX_RGB(0x9AA0AD), placeholder, 0, it->w - 18);
    }
    if (focused) {
        const int cx = text_width_n(face_regular, fs, t, shown_at(n, v, b->caret), 0);
        gfx_fill(&inner, cx - sx, 6, 2, it->h - 12, GFX_RGB(ui_accent));
    }
}

/* -- text selected in the page --------------------------------------------------------------------- */

static int tpos_cmp(tpos_t a, tpos_t b)
{
    return a.item != b.item ? a.item - b.item : a.off - b.off;
}

static int item_x_of(const item_t *it, int off)
{
    if (it->font == FONT_MONO) {
        return chars_in(it->text, off) * 8;
    }
    return text_width_n(face_of(it->font), it->size, it->text, off, 0);
}

static int item_off_at(const item_t *it, int x)
{
    if (it->font == FONT_MONO) {
        int c = (x + 4) / 8, i = 0;
        while (c > 0 && i < it->len) {
            i = utf8_next(it->text, i, it->len);
            c--;
        }
        return i;
    }
    return fit_at(face_of(it->font), it->size, it->text, it->len, x);
}

/* The place in the text nearest (x, y) of the page: 1 if there is text at all. */
static int text_at(const page_t *p, int x, int y, tpos_t *out)
{
    int best = -1, best_d = 1 << 30, above = -1, above_y = -(1 << 30);
    for (int i = 0; i < p->nitems; i++) {
        const item_t *it = &p->items[i];
        if (it->kind != IT_TEXT || it->len == 0) {
            continue;
        }
        if (y >= it->y && y < it->y + it->h) {
            const int d = x < it->x ? it->x - x : x > it->x + it->w ? x - it->x - it->w : 0;
            if (d < best_d) {
                best_d = d, best = i;
            }
        } else if (it->y + it->h <= y && it->y > above_y) {
            above_y = it->y, above = i;
        }
    }
    if (best >= 0) {
        out->item = best;
        out->off  = item_off_at(&p->items[best], x - p->items[best].x);
        return 1;
    }
    if (above >= 0) {
        out->item = above;
        out->off  = p->items[above].len;
        return 1;
    }
    return 0;
}

static void sel_range(const web_t *b, tpos_t *a, tpos_t *z)
{
    if (tpos_cmp(b->sel_a, b->sel_b) <= 0) {
        *a = b->sel_a, *z = b->sel_b;
    } else {
        *a = b->sel_b, *z = b->sel_a;
    }
}

/* The selected text, lines broken where the page breaks them: kmalloc'd. */
static char *selected_text(const web_t *b, size_t *len)
{
    const page_t *p = b->page;
    *len            = 0;
    if (p == NULL || !b->sel) {
        return NULL;
    }
    tpos_t a, z;
    sel_range(b, &a, &z);
    size_t need = 16;
    for (int i = a.item; i <= z.item && i < p->nitems; i++) {
        need += (size_t)p->items[i].len + 2;
    }
    char *out = kmalloc(need);
    if (out == NULL) {
        return NULL;
    }
    size_t        o    = 0;
    const item_t *prev = NULL;
    for (int i = a.item; i <= z.item && i < p->nitems; i++) {
        const item_t *it = &p->items[i];
        if (it->kind != IT_TEXT) {
            continue;
        }
        const int from = i == a.item ? a.off : 0, to = i == z.item ? z.off : it->len;
        if (to <= from) {
            continue;
        }
        if (prev != NULL) {
            if (it->y >= prev->y + prev->h / 2 || it->y + it->h <= prev->y) {
                out[o++] = '\n';
            } else if (it->x > prev->x + prev->w + 1) {
                out[o++] = ' ';
            }
        }
        memcpy(out + o, it->text + from, (size_t)(to - from));
        o += (size_t)(to - from);
        prev = it;
    }
    out[o] = '\0';
    *len   = o;
    return out;
}

static void copy_selection(window_t *w)
{
    size_t n;
    char  *t = selected_text(W(w), &n);
    if (t != NULL && n > 0) {
        nysh_set_clipboard(t, n);
        notice(W(w), "Copied.");
    }
    kfree(t);
}

static void select_all(web_t *b)
{
    const page_t *p = b->page;
    if (p == NULL) {
        return;
    }
    int first = -1, last = -1;
    for (int i = 0; i < p->nitems; i++) {
        if (p->items[i].kind == IT_TEXT) {
            first = first < 0 ? i : first;
            last  = i;
        }
    }
    if (first >= 0) {
        b->sel        = 1;
        b->sel_a.item = first, b->sel_a.off = 0;
        b->sel_b.item = last, b->sel_b.off = p->items[last].len;
    }
}

/* A word, at a place: its ends. */
static void select_word(web_t *b, tpos_t at)
{
    const item_t *it = &b->page->items[at.item];
    int           s = at.off, e = at.off;
    while (s > 0 && word_char(it->text[s - 1])) {
        s--;
    }
    while (e < it->len && word_char(it->text[e])) {
        e++;
    }
    if (s == e && e < it->len) {
        e = utf8_next(it->text, e, it->len);
    }
    b->sel        = 1;
    b->sel_a.item = b->sel_b.item = at.item;
    b->sel_a.off  = s;
    b->sel_b.off  = e;
}

/* -- drawing ------------------------------------------------------------------------------------------- */

static void draw_item(canvas_t *c, web_t *b, page_t *p, const item_t *it, int dy)
{
    const int x = it->x, y = it->y - dy;
    switch (it->kind) {
    case IT_RECT: {
        const int r = it->radius > 0 && it->w > 2 * it->radius && it->h > 2 * it->radius ? it->radius : 0;
        if (it->color2 != 0) {
            /* A gradient, top to bottom. */
            if (r > 0) {
                gfx_rrect_gradient(c, x, y, it->w, it->h, r, argb(it->color), argb(it->color2));
            } else {
                gfx_gradient(c, x, y, it->w, it->h, argb(it->color), argb(it->color2));
            }
        } else if (r > 0) {
            gfx_rrect(c, x, y, it->w, it->h, r, argb(it->color));
        } else {
            gfx_fill(c, x, y, it->w, it->h, argb(it->color));
        }
        break;
    }
    case IT_BORDER: {
        /* A border with round corners: a stroke for each pixel of its width. */
        for (int i = 0; i < it->size && it->w > 2 * i + 2 && it->h > 2 * i + 2; i++) {
            const int r = it->radius - i > 0 ? it->radius - i : 0;
            gfx_rrect_stroke(c, x + i, y + i, it->w - 2 * i, it->h - 2 * i, r, argb(it->color));
        }
        break;
    }
    case IT_TEXT: {
        const int      hover = it->link >= 0 && it->link == b->hover_link;
        const uint32_t col   = GFX_RGB(it->color);
        if (it->font == FONT_MONO) {
            ui_mono(c, x, y + it->base - 12, it->text, it->len, col);
        } else {
            char      buf[512];
            const int n = it->len < (int)sizeof(buf) - 1 ? it->len : (int)sizeof(buf) - 1;
            memcpy(buf, it->text, (size_t)n);
            buf[n] = '\0';
            text_draw(c, face_of(it->font), it->size, x, y + it->base, col, buf);
        }
        if (it->underline || hover) {
            gfx_fill(c, x, y + it->base + 2, it->w, it->size >= 22 ? 2 : 1, col);
        }
        if (it->strike) {
            gfx_fill(c, x, y + it->base - it->size * 3 / 10, it->w, 1, col);
        }
        break;
    }
    case IT_IMAGE: {
        image_t *im = it->image >= 0 && it->image < p->nimages ? &p->images[it->image] : NULL;
        if (im != NULL && im->svg != NULL && it->w > 0 && it->h > 0 && it->w <= 2048 && it->h <= 2048 &&
            (im->pixels == NULL || im->pixels->w != it->w || im->pixels->h != it->h)) {
            /* Drawn at the size it is shown, in the colour of the text around it. */
            const char    *why;
            const uint32_t ink = it->node != NULL && it->node->style != NULL ? it->node->style->color : 0x1D2027;
            surface_t     *s   = svg_render_color(im->svg, im->svg_len, it->w, it->h, ink, &why);
            if (s != NULL) {
                surface_free(im->pixels);
                im->pixels = s;
            }
        }
        if (im != NULL && im->pixels != NULL) {
            gfx_blit_scaled(c, rect_make(x, y, it->w, it->h), im->pixels, rect_make(0, 0, im->pixels->w, im->pixels->h), 255);
        } else if (im == NULL || !im->failed) {
            gfx_rrect(c, x, y, it->w, it->h, 4, GFX_RGB(0xEEF0F4));
        }
        break;
    }
    case IT_BULLET:
        if (it->font != 0) {
            /* A <summary>'s triangle: pointing right when closed, down when open. */
            path_t         tp;
            static int32_t segs[8][4];
            const int      s = it->h;
            path_init(&tp, segs, 8);
            if (it->font == 2) {
                path_move(&tp, FX(x), FX(y + s / 5));
                path_line(&tp, FX(x + s), FX(y + s / 5));
                path_line(&tp, FX(x) + FX(s) / 2, FX(y + s));
            } else {
                path_move(&tp, FX(x + s / 5), FX(y));
                path_line(&tp, FX(x + s), FX(y) + FX(s) / 2);
                path_line(&tp, FX(x + s / 5), FX(y + s));
            }
            path_close(&tp);
            path_fill(c, &tp, GFX_RGB(it->color));
        } else if (it->base == LS_SQUARE) {
            gfx_fill(c, x, y, it->w, it->h, GFX_RGB(it->color));
        } else if (it->base == LS_CIRCLE) {
            gfx_circle(c, FX(x) + FX(it->w) / 2, FX(y) + FX(it->h) / 2, FX(it->w) / 2, GFX_RGB(it->color));
            gfx_circle(c, FX(x) + FX(it->w) / 2, FX(y) + FX(it->h) / 2, FX(it->w) / 2 - FX(1), GFX_RGB(0xFFFFFF));
        } else {
            gfx_circle(c, FX(x) + FX(it->w) / 2, FX(y) + FX(it->h) / 2, FX(it->w) / 2, GFX_RGB(it->color));
        }
        break;
    case IT_FIELD: draw_field(c, b, p, it, x, y); break;
    default: break;
    }
}

enum { B_NONE, B_BACK, B_FWD, B_RELOAD, B_HOME, B_ADDR };

static rect_t btn_rect(const window_t *w, int b)
{
    switch (b) {
    case B_BACK: return rect_make(10, TABS_H + 11, 30, 30);
    case B_FWD: return rect_make(42, TABS_H + 11, 30, 30);
    case B_RELOAD: return rect_make(74, TABS_H + 11, 30, 30);
    case B_HOME: return rect_make(106, TABS_H + 11, 30, 30);
    case B_ADDR: return rect_make(146, TABS_H + 9, w->content->w - 160, 34);
    default: return rect_make(0, 0, 0, 0);
    }
}

static rect_t star_rect(const window_t *w)
{
    const rect_t a = btn_rect(w, B_ADDR);
    return rect_make(a.x + a.w - 36, a.y + 3, 28, a.h - 6);
}

/* The zoom, shown in the bar when it is not 100%: a click puts it back. */
static rect_t zoom_rect(const window_t *w)
{
    const rect_t s = star_rect(w);
    return rect_make(s.x - 54, s.y + 2, 50, s.h - 4);
}

static rect_t tab_rect(const window_t *w, int i)
{
    const bw_t *bw    = BW(w);
    const int   avail = w->content->w - 16 - 36;
    int         tw    = bw->n > 0 ? avail / bw->n - 4 : 220;
    tw                = tw > 230 ? 230 : tw < 60 ? 60 : tw;
    return rect_make(8 + i * (tw + 4), 6, tw, TABS_H - 6);
}

static rect_t tab_close_rect(rect_t t)
{
    return rect_make(t.x + t.w - 24, t.y + (t.h - 18) / 2, 18, 18);
}

static rect_t plus_rect(const window_t *w)
{
    const rect_t t = tab_rect(w, BW(w)->n);
    return rect_make(t.x, 9, 26, TABS_H - 14);
}

static rect_t find_field_rect(const window_t *w)
{
    (void)w;
    return rect_make(14, TABS_H + BAR_H + 6, 280, FIND_H - 12);
}

/* 0 previous, 1 next, 2 close. */
static rect_t find_btn_rect(const window_t *w, int k)
{
    const rect_t f = find_field_rect(w);
    return k == 2 ? rect_make(w->content->w - 38, f.y, 28, f.h) : rect_make(f.x + f.w + 100 + k * 34, f.y, 30, f.h);
}

static rect_t sugg_rect(const window_t *w)
{
    const rect_t a = btn_rect(w, B_ADDR);
    return rect_make(a.x, a.y + a.h + 4, a.w, BW(w)->nsugg * SUGG_ROW + 12);
}

/* An open <select>: its rows, options and group names, and where the list goes. */
static int drop_rows(node_t *sel, node_t **rows, int max)
{
    int n = 0;
    for (node_t *c = sel->first; c != NULL && n < max; c = c->next) {
        if (c->tag == TAG_OPTION) {
            rows[n++] = c;
        } else if (c->tag == TAG_OPTGROUP) {
            rows[n++] = c;
            for (node_t *o = c->first; o != NULL && n < max; o = o->next) {
                if (o->tag == TAG_OPTION) {
                    rows[n++] = o;
                }
            }
        }
    }
    return n;
}

#define DROP_MAX 400

static rect_t drop_rect(const window_t *w, int nrows)
{
    const web_t  *b = W(w);
    const page_t *p = b->page;
    const int     i = p != NULL && b->drop != NULL ? item_of_field(p, b->drop) : -1;
    if (i < 0) {
        return rect_make(0, 0, 0, 0);
    }
    const item_t *it    = &p->items[i];
    const int     shown = nrows < DROP_ROWS ? nrows : DROP_ROWS;
    const int     h     = shown * DROP_ROW + 8;
    int           x     = it->x, y = it->y - b->scroll + page_top(w) + it->h + 2;
    int           wd    = it->w < 160 ? 160 : it->w;
    if (y + h > w->content->h - 4) {
        y = it->y - b->scroll + page_top(w) - h - 2;
    }
    y  = y < page_top(w) ? page_top(w) : y;
    x  = x + wd > w->content->w - 14 ? w->content->w - 14 - wd : x;
    return rect_make(x < 4 ? 4 : x, y, wd, h);
}

/* -- bookmarks ---------------------------------------------------------------------------------- */

static void toggle_bookmark(window_t *w)
{
    web_t *b = W(w);
    if (b == NULL || b->url[0] == '\0' || strcmp(b->url, HOME) == 0) {
        return;
    }
    const int kept = web_bookmark_toggle(b->url, b->page != NULL ? b->page->doc.title : b->url);
    gui_notify(kept ? "Bookmarked" : "Bookmark removed", kept ? "It is on the start page now." : "It is no longer on the start page.");
}

/* -- finding in the page ---------------------------------------------------------------------- */

static void find_matches(window_t *w)
{
    bw_t   *bw = BW(w);
    web_t  *b  = W(w);
    bw->nmatch = 0;
    if (b == NULL || b->page == NULL || bw->qn == 0) {
        return;
    }
    const page_t  *p    = b->page;
    struct script *held = web_script_lock(b->page); /* Scripts: its items hold still */
    for (int i = 0; i < p->nitems && bw->nmatch < MATCH_MAX; i++) {
        const item_t *it = &p->items[i];
        if (it->kind != IT_TEXT) {
            continue;
        }
        for (int k = 0; k + bw->qn <= it->len && bw->nmatch < MATCH_MAX; k++) {
            int j = 0;
            while (j < bw->qn && lower_c((unsigned char)it->text[k + j]) == lower_c((unsigned char)bw->q[j])) {
                j++;
            }
            if (j == bw->qn) {
                bw->m[bw->nmatch].item = i, bw->m[bw->nmatch].off = k, bw->nmatch++;
                k += bw->qn - 1;
            }
        }
    }
    web_script_unlock(held);
    bw->match = bw->match < bw->nmatch ? bw->match : 0;
}

static void scroll_to(window_t *w, int s);

static void show_match(window_t *w)
{
    bw_t  *bw = BW(w);
    web_t *b  = W(w);
    if (bw->nmatch == 0 || b->page == NULL || bw->m[bw->match].item >= b->page->nitems) {
        return;
    }
    const item_t *it = &b->page->items[bw->m[bw->match].item];
    if (it->y < b->scroll + 20 || it->y + it->h > b->scroll + page_h(w) - 20) {
        scroll_to(w, it->y - page_h(w) / 3);
    }
}

/* The first item of n or what is in it: where an element is on the page. */
static int item_within(const page_t *p, const node_t *n)
{
    for (int i = 0; i < p->nitems; i++) {
        for (const node_t *a = p->items[i].node; a != NULL; a = a->parent) {
            if (a == n) {
                return i;
            }
        }
    }
    return -1;
}

static void scroll_into_view(window_t *w, node_t *n)
{
    web_t *b = W(w);
    if (b->page == NULL || n == NULL) {
        return;
    }
    const int i = item_within(b->page, n);
    if (i >= 0) {
        const item_t *it = &b->page->items[i];
        if (it->y < b->scroll + 10 || it->y + it->h > b->scroll + page_h(w) - 10) {
            scroll_to(w, it->y - page_h(w) / 3);
        }
    }
}

/* A place in the page by its name: an element's id, or an old <a name>. */
static node_t *anchor_node(node_t *n, const char *name, int depth)
{
    for (node_t *c = n->first; c != NULL && depth < 256; c = c->next) {
        if (c->type != NODE_ELEMENT) {
            continue;
        }
        const char *id = node_attr(c, "id");
        const char *nm = c->tag == TAG_A ? node_attr(c, "name") : NULL;
        if ((id != NULL && strcmp(id, name) == 0) || (nm != NULL && strcmp(nm, name) == 0)) {
            return c;
        }
        node_t *f = anchor_node(c, name, depth + 1);
        if (f != NULL) {
            return f;
        }
    }
    return NULL;
}

static int scroll_to_anchor(window_t *w, const char *name)
{
    web_t *b = W(w);
    if (b->page == NULL || b->page->doc.root == NULL || name[0] == '\0') {
        return 0;
    }
    char plain[128];
    size_t o = 0;
    for (const char *s = name; *s != '\0' && o + 1 < sizeof(plain); s++) {
        if (*s == '%' && s[1] != '\0' && s[2] != '\0') {
            int v = 0;
            for (int k = 1; k <= 2; k++) {
                const char ch = s[k];
                v = v * 16 + (ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : 0);
            }
            plain[o++] = (char)v;
            s += 2;
        } else {
            plain[o++] = *s;
        }
    }
    plain[o]  = '\0';
    node_t *n = anchor_node(b->page->doc.root, plain, 0);
    if (n == NULL) {
        return 0;
    }
    const int i = item_within(b->page, n);
    if (i < 0) {
        return 0;
    }
    scroll_to(w, b->page->items[i].y - 8);
    return 1;
}

static void lock_glyph(canvas_t *c, int x, int y, uint32_t col)
{
    gfx_rrect(c, x, y + 6, 12, 9, 2, col);
    gfx_rrect_stroke(c, x + 2, y, 8, 10, 4, col);
    gfx_rrect_stroke(c, x + 3, y + 1, 6, 8, 3, col);
}

static void reload_glyph(canvas_t *c, int cx, int cy, uint32_t col, int stop)
{
    if (stop) {
        path_t         p;
        static int32_t segs[64][4];
        path_init(&p, segs, 64);
        path_stroke(&p, FX(cx - 5), FX(cy - 5), FX(cx + 5), FX(cy + 5), FX(2));
        path_stroke(&p, FX(cx + 5), FX(cy - 5), FX(cx - 5), FX(cy + 5), FX(2));
        path_fill(c, &p, col);
        return;
    }
    /* A ring with a gap, and the head of an arrow. */
    gfx_circle(c, FX(cx), FX(cy), FX(7), col);
    gfx_circle(c, FX(cx), FX(cy), FX(5), GFX_RGB(0xF3F4F8));
    gfx_fill(c, cx, cy - 8, 8, 6, GFX_RGB(0xF3F4F8));
    path_t         p;
    static int32_t segs[32][4];
    path_init(&p, segs, 32);
    path_move(&p, FX(cx + 1), FX(cy - 10));
    path_line(&p, FX(cx + 6), FX(cy - 6));
    path_line(&p, FX(cx + 1), FX(cy - 2));
    path_close(&p);
    path_fill(c, &p, col);
}

static void home_glyph(canvas_t *c, int cx, int cy, uint32_t col)
{
    path_t         p;
    static int32_t segs[32][4];
    path_init(&p, segs, 32);
    path_move(&p, FX(cx), FX(cy - 8));
    path_line(&p, FX(cx + 8), FX(cy - 1));
    path_line(&p, FX(cx - 8), FX(cy - 1));
    path_close(&p);
    path_fill(c, &p, col);
    gfx_fill(c, cx - 5, cy - 1, 10, 8, col);
    gfx_fill(c, cx - 1, cy + 2, 3, 5, GFX_RGB(0xF3F4F8));
}

/* How far a load has come, 0-1000: by time while it is asked for, then by pictures. */
static int progress_of(const web_t *b)
{
    const load_t *l = b->load;
    if (l == NULL) {
        return 1000;
    }
    if (!l->done) {
        const uint64_t ms = (timer_now_ns() - b->load_t0) / 1000000;
        const int      t  = (int)(ms > 20000 ? 20000 : ms);
        return (l->phase >= 1 ? 450 : 50) + (l->phase >= 1 ? 150 : 400) * t / (t + 1500);
    }
    const int nw = l->nwant;
    return nw == 0 ? 1000 : 650 + 350 * l->ndone / nw;
}

static void draw_window(window_t *w, canvas_t *c)
{
    web_t    *b  = W(w);
    bw_t     *bw = BW(w);
    const int cw = w->content->w, ch = w->content->h;
    const int top = page_top(w), ph = page_h(w);
    page_t   *p  = b->page;

    /* The page. */
    gfx_fill(c, 0, top, cw, ph, p != NULL && p->bg != 0 ? argb(p->bg | 0xFF000000u) : GFX_RGB(0xFFFFFF));
    if (p != NULL) {
        canvas_t pc = canvas_sub(c, 0, top, cw - 12, ph);
        for (int i = 0; i < p->nitems; i++) {
            const item_t *it = &p->items[i];
            if (it->y + it->h < b->scroll || it->y > b->scroll + ph) {
                continue;
            }
            draw_item(&pc, b, p, it, b->scroll);
        }
        /* The selection, over its text. */
        if (b->sel) {
            tpos_t a, z;
            sel_range(b, &a, &z);
            for (int i = a.item; i <= z.item && i < p->nitems; i++) {
                const item_t *it = &p->items[i];
                if (it->kind != IT_TEXT || it->y + it->h < b->scroll || it->y > b->scroll + ph) {
                    continue;
                }
                const int from = i == a.item ? a.off : 0, to = i == z.item ? z.off : it->len;
                if (to <= from) {
                    continue;
                }
                const int x0 = item_x_of(it, from), x1 = item_x_of(it, to);
                gfx_fill(&pc, it->x + x0, it->y - b->scroll, x1 - x0, it->h, gfx_rgba(ui_accent, 80));
            }
        }
        /* The scroll bar. */
        if (p->height > ph) {
            const int track = ph - 8, thumb = track * ph / p->height < 30 ? 30 : track * ph / p->height;
            const int pos   = (track - thumb) * b->scroll / (p->height - ph);
            gfx_rrect(c, cw - 9, top + 4 + pos, 6, thumb, 3, gfx_rgba(0x30333C, b->dragging_bar ? 150 : 90));
        }
    }
    /* What was found, marked over the text: the one picked stronger. */
    if (p != NULL && bw->find && bw->nmatch > 0) {
        canvas_t pc = canvas_sub(c, 0, top, cw - 12, ph);
        for (int i = 0; i < bw->nmatch; i++) {
            if (bw->m[i].item >= p->nitems) {
                continue; /* found before a script laid the page out again */
            }
            const item_t *it = &p->items[bw->m[i].item];
            if (it->y + it->h < b->scroll || it->y > b->scroll + ph) {
                continue;
            }
            const int x0 = item_x_of(it, bw->m[i].off), x1 = item_x_of(it, bw->m[i].off + bw->qn);
            gfx_rrect(&pc, it->x + x0 - 1, it->y - b->scroll, x1 - x0 + 2, it->h, 3,
                      i == bw->match ? gfx_rgba(0xFF9632, 150) : gfx_rgba(0xFFD54F, 120));
        }
    }
    if (bw->console) {
        /* Scripts: the page's console, the newest lines at the bottom. */
        const int hh = ph / 2 < 240 ? ph / 2 : 240, y0 = top + ph - hh;
        gfx_fill(c, 0, y0, cw, hh, gfx_rgba(0x16171C, 235));
        text_draw(c, face_regular, 12, 12, y0 + 16, GFX_RGB(0x9AA0AD), "Console (F12 to close)");
        char line[256];
        int  n = 0, level = 0;
        while (p != NULL && n < 4096 && web_script_console(p, n, line, sizeof(line), &level)) {
            n++;
        }
        const int rows = (hh - 30) / 16;
        if (n == 0) {
            text_draw(c, face_of(FONT_MONO), 12, 12, y0 + 40, GFX_RGB(0x6C7180),
                      p != NULL && p->script != NULL ? "Nothing yet." : "This page runs no scripts.");
        }
        for (int i = n > rows ? n - rows : 0, y = y0 + 40; i < n; i++, y += 16) {
            web_script_console(p, i, line, sizeof(line), &level);
            const uint32_t col = level == 3 ? 0xFF7B72 : level == 2 ? 0xE3B341 : level == 4 ? 0x8B949E : 0xE6EDF3;
            text_draw_ex(c, face_of(FONT_MONO), 12, 12, y, GFX_RGB(col), line, 0, cw - 24);
        }
    }
    const int ch0 = chrome_h(w);
    if (cert_line(b)) {
        gfx_fill(c, 0, ch0, cw, STATUS_H, GFX_RGB(0xFFF1D6));
        char line[160];
        ksnprintf(line, sizeof(line), "Not verified: %s. Anyone on the way could read or change this page.", b->trust);
        text_draw_ex(c, face_regular, 12, 14, ch0 + 16, GFX_RGB(0x8A5A00), line, 0, cw - 28);
    }

    /* An open <select>'s list, over the page. */
    if (p != NULL && b->drop != NULL) {
        node_t   *rows[DROP_MAX];
        const int n = drop_rows(b->drop, rows, DROP_MAX);
        const rect_t r = drop_rect(w, n);
        if (r.w > 0) {
            gfx_rrect(c, r.x + 1, r.y + 3, r.w, r.h, 9, gfx_rgba(0x000000, 40));
            gfx_rrect(c, r.x, r.y, r.w, r.h, 9, GFX_RGB(0xFFFFFF));
            gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 9, GFX_RGB(0xC9CDD6));
            canvas_t  dc     = canvas_sub(c, r.x, r.y + 4, r.w, r.h - 8);
            node_t   *chosen = select_chosen(b->drop);
            for (int k = b->drop_scroll; k < n && k < b->drop_scroll + DROP_ROWS; k++) {
                const int ry    = (k - b->drop_scroll) * DROP_ROW;
                const int group = rows[k]->tag == TAG_OPTGROUP;
                const int off   = !group && option_disabled(rows[k]);
                char      label[200];
                if (group) {
                    const char *l = node_attr(rows[k], "label");
                    ksnprintf(label, sizeof(label), "%s", l != NULL ? l : "");
                } else {
                    option_label(rows[k], label, sizeof(label));
                }
                if (!group && !off && k == b->drop_hover) {
                    gfx_rrect(&dc, 4, ry, r.w - 8, DROP_ROW, 6, GFX_RGB(ui_accent));
                }
                const uint32_t col = !group && !off && k == b->drop_hover ? 0xFFFFFF : group ? 0x6C7180 : off ? 0xB0B4BE : 0x22252E;
                if (rows[k] == chosen) {
                    ui_glyph(&dc, GLYPH_CHECK, 16, ry + DROP_ROW / 2, 10, GFX_RGB(col));
                }
                text_draw_ex(&dc, group ? face_bold : face_regular, 13, group ? 12 : 28, ry + 17, GFX_RGB(col), label, 0, r.w - 40);
            }
            if (n > DROP_ROWS) {
                const int track = r.h - 12, thumb = track * DROP_ROWS / n;
                gfx_rrect(c, r.x + r.w - 7, r.y + 6 + (track - thumb) * b->drop_scroll / (n - DROP_ROWS), 4, thumb, 2,
                          gfx_rgba(0x30333C, 90));
            }
        }
    }

    /* The tabs, and a + for another. */
    gfx_fill(c, 0, 0, cw, TABS_H, GFX_RGB(0xE4E6EC));
    for (int i = 0; i < bw->n; i++) {
        const rect_t r  = tab_rect(w, i);
        const web_t *t  = bw->tab[i];
        const int    on = i == bw->cur;
        if (on) {
            gfx_rrect(c, r.x, r.y, r.w, r.h + 10, 9, GFX_RGB(0xF3F4F8));
        } else if (bw->hover_tab == i) {
            gfx_rrect(c, r.x, r.y, r.w, r.h - 3, 9, gfx_rgba(0xFFFFFF, 120));
        }
        const char *title = t->page != NULL && t->page->doc.title[0] != '\0' ? t->page->doc.title
                            : t->load != NULL && !t->load->done              ? "Loading\xE2\x80\xA6"
                            : t->url[0] != '\0' && strcmp(t->url, HOME) != 0 ? t->url
                                                                             : "New Tab";
        const int loading = t->load != NULL && !t->load->done;
        if (loading) {
            /* A dot going round. */
            const int a = (int)((timer_now_ns() / 1000000) % 1000) * 1024 / 1000;
            gfx_circle(c, FX(r.x + 14), FX(r.y + r.h / 2), FX(5), gfx_rgba(ui_accent, 60));
            gfx_circle(c, FX(r.x + 14) + gfx_cos(a) * 4 / 64, FX(r.y + r.h / 2) + gfx_sin(a) * 4 / 64, FX(2), GFX_RGB(ui_accent));
        }
        text_draw_ex(c, on ? face_bold : face_regular, 12, r.x + (loading ? 26 : 12), r.y + r.h / 2 + 4,
                     GFX_RGB(on ? 0x1D2027 : 0x4F5563), title, 0, r.w - (loading ? 26 : 12) - 28);
        const rect_t x = tab_close_rect(r);
        if (bw->hover_close == i) {
            gfx_rrect(c, x.x, x.y, x.w, x.h, 5, gfx_rgba(0x1D2027, 30));
        }
        if (on || bw->hover_tab == i) {
            text_draw_centered(c, face_regular, 15, x.x + x.w / 2, x.y + x.h / 2 + 5, GFX_RGB(0x5A5F6B), "\xC3\x97");
        }
    }
    if (bw->n < TABS_MAX) {
        const rect_t pr = plus_rect(w);
        if (bw->hover_plus) {
            gfx_rrect(c, pr.x, pr.y, pr.w, pr.h, 6, gfx_rgba(0x1D2027, 20));
        }
        ui_glyph(c, GLYPH_PLUS, pr.x + pr.w / 2, pr.y + pr.h / 2, 12, GFX_RGB(0x4F5563));
    }

    /* The find bar. */
    if (bw->find) {
        const int fy = TABS_H + BAR_H;
        gfx_fill(c, 0, fy, cw, FIND_H, GFX_RGB(0xF3F4F8));
        gfx_fill(c, 0, fy + FIND_H - 1, cw, 1, GFX_RGB(0xDCDFE6));
        const rect_t f = find_field_rect(w);
        gfx_rrect(c, f.x, f.y, f.w, f.h, 8, GFX_RGB(0xFFFFFF));
        gfx_rrect_stroke(c, f.x, f.y, f.w, f.h, 8, GFX_RGB(bw->find_typing ? ui_accent : 0xD7DAE2));
        canvas_t fc = canvas_sub(c, f.x + 10, f.y, f.w - 20, f.h);
        if (bw->qn > 0) {
            if (bw->find_typing && bw->q_caret != bw->q_anchor) {
                const int a0 = bw->q_caret < bw->q_anchor ? bw->q_caret : bw->q_anchor;
                const int a1 = bw->q_caret < bw->q_anchor ? bw->q_anchor : bw->q_caret;
                const int x0 = text_width_n(face_regular, 13, bw->q, a0, 0), x1 = text_width_n(face_regular, 13, bw->q, a1, 0);
                gfx_fill(&fc, x0, 6, x1 - x0, f.h - 12, gfx_rgba(ui_accent, 70));
            }
            text_draw(&fc, face_regular, 13, 0, f.h / 2 + 5, GFX_RGB(0x1D2027), bw->q);
        } else {
            text_draw(&fc, face_regular, 13, 0, f.h / 2 + 5, GFX_RGB(0x9AA0AD), "Find in the page");
        }
        if (bw->find_typing) {
            const int qx = text_width_n(face_regular, 13, bw->q, bw->q_caret, 0);
            gfx_fill(&fc, qx, 6, 2, f.h - 12, GFX_RGB(ui_accent));
        }
        char count[32] = "";
        if (bw->qn > 0) {
            if (bw->nmatch == 0) {
                ksnprintf(count, sizeof(count), "No matches");
            } else {
                ksnprintf(count, sizeof(count), "%d of %d%s", bw->match + 1, bw->nmatch, bw->nmatch == MATCH_MAX ? "+" : "");
            }
        }
        text_draw(c, face_regular, 12, f.x + f.w + 12, f.y + f.h / 2 + 4, GFX_RGB(bw->qn > 0 && bw->nmatch == 0 ? 0xC0392B : 0x6C7180), count);
        for (int k = 0; k < 3; k++) {
            const rect_t r = find_btn_rect(w, k);
            if (k == 2) {
                text_draw_centered(c, face_regular, 15, r.x + r.w / 2, r.y + r.h / 2 + 5, GFX_RGB(0x5A5F6B), "\xC3\x97");
            } else {
                ui_glyph(c, k == 0 ? GLYPH_BACK : GLYPH_FORWARD, r.x + r.w / 2, r.y + r.h / 2, 12, GFX_RGB(0x3A3E49));
            }
        }
    }

    /* The toolbar. */
    gfx_fill(c, 0, TABS_H, cw, BAR_H, GFX_RGB(0xF3F4F8));
    gfx_fill(c, 0, TABS_H + BAR_H - 1, cw, 1, GFX_RGB(0xDCDFE6));
    for (int k = B_BACK; k <= B_HOME; k++) {
        const rect_t r       = btn_rect(w, k);
        const int    enabled = k == B_BACK ? b->nback > 0 : k == B_FWD ? b->nfwd > 0 : 1;
        const uint32_t col   = GFX_RGB(enabled ? 0x3A3E49 : 0xB4B8C2);
        if (enabled && b->hover_btn == k) {
            gfx_rrect(c, r.x, r.y, r.w, r.h, 8, GFX_RGB(0xE3E5EB));
        }
        const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        if (k == B_BACK) {
            ui_glyph(c, GLYPH_BACK, cx, cy, 14, col);
        } else if (k == B_FWD) {
            ui_glyph(c, GLYPH_FORWARD, cx, cy, 14, col);
        } else if (k == B_RELOAD) {
            reload_glyph(c, cx, cy, col, b->load != NULL && !b->load->done);
        } else {
            home_glyph(c, cx, cy, col);
        }
    }
    const rect_t a = btn_rect(w, B_ADDR);
    gfx_rrect(c, a.x, a.y, a.w, a.h, 17, GFX_RGB(0xFFFFFF));
    gfx_rrect_stroke(c, a.x, a.y, a.w, a.h, 17, GFX_RGB(b->addr_focus ? ui_accent : 0xD7DAE2));
    int tx = a.x + 16;
    if (!b->addr_focus && b->url[0] != '\0' && strncmp(b->url, "about:", 6) != 0 && b->secure) {
        lock_glyph(c, tx, a.y + 9, GFX_RGB(b->verified ? 0x23A55A : 0xE38A00));
        tx += 20;
    }
    int right = a.x + a.w - 12;
    /* The star: this page kept, or not yet. */
    if (!b->addr_focus && b->url[0] != '\0' && strcmp(b->url, HOME) != 0) {
        const rect_t sr = star_rect(w);
        const int    on = web_bookmarked(b->url);
        if (bw->hover_star) {
            gfx_rrect(c, sr.x, sr.y, sr.w, sr.h, 8, GFX_RGB(0xEEF0F4));
        }
        text_draw_centered(c, face_regular, 17, sr.x + sr.w / 2, sr.y + sr.h / 2 + 6, GFX_RGB(on ? 0xF5A623 : 0x9AA0AD),
                           on ? "\xE2\x98\x85" : "\xE2\x98\x86");
        right = sr.x - 4;
    }
    if (!b->addr_focus && b->zoom != 100) {
        const rect_t zr = zoom_rect(w);
        char         zt[16];
        ksnprintf(zt, sizeof(zt), "%d%%", b->zoom);
        gfx_rrect(c, zr.x, zr.y, zr.w, zr.h, 8, GFX_RGB(0xEEF0F4));
        text_draw_centered(c, face_regular, 12, zr.x + zr.w / 2, zr.y + zr.h / 2 + 4, GFX_RGB(0x4F5563), zt);
        right = zr.x - 4;
    }
    canvas_t ac = canvas_sub(c, tx, a.y, right - tx, a.h);
    if (b->addr_focus) {
        const int full = text_width(face_regular, 14, b->addr);
        const int cxp  = text_width_n(face_regular, 14, b->addr, b->addr_caret, 0);
        const int off  = cxp > ac.clip.w - 10 ? cxp - (ac.clip.w - 10) : 0;
        if (b->addr_caret != b->addr_anchor) {
            const int a0 = b->addr_caret < b->addr_anchor ? b->addr_caret : b->addr_anchor;
            const int a1 = b->addr_caret < b->addr_anchor ? b->addr_anchor : b->addr_caret;
            const int x0 = text_width_n(face_regular, 14, b->addr, a0, 0), x1 = text_width_n(face_regular, 14, b->addr, a1, 0);
            gfx_rrect(&ac, x0 - off - 1, 8, x1 - x0 + 2, a.h - 16, 4, gfx_rgba(ui_accent, 70));
        }
        text_draw(&ac, face_regular, 14, -off, a.h / 2 + 5, GFX_RGB(0x1D2027), b->addr);
        gfx_fill(&ac, cxp - off, 9, 2, a.h - 18, GFX_RGB(ui_accent));
        (void)full;
    } else if (b->url[0] == '\0' || strcmp(b->url, HOME) == 0) {
        text_draw(&ac, face_regular, 14, 0, a.h / 2 + 5, GFX_RGB(0x9AA0AD), "Search or type an address");
    } else {
        /* The host dark, the rest of the address light. */
        const char *u    = b->url;
        const char *host = strstr(u, "://");
        host             = host != NULL ? host + 3 : u;
        const char *rest = host;
        while (*rest != '\0' && *rest != '/') {
            rest++;
        }
        char         h[160];
        const size_t hl = (size_t)(rest - host) < sizeof(h) - 1 ? (size_t)(rest - host) : sizeof(h) - 1;
        memcpy(h, host, hl);
        h[hl]        = '\0';
        if (strncmp(u, "http", 4) != 0) {
            ksnprintf(h, sizeof(h), "%.150s", u); /* about:, file:, view-source: as they are */
            rest = "";
        }
        const int w1 = text_draw(&ac, face_regular, 14, 0, a.h / 2 + 5, GFX_RGB(0x1D2027), h);
        if (rest[0] != '\0' && strcmp(rest, "/") != 0) {
            text_draw_ex(&ac, face_regular, 14, w1, a.h / 2 + 5, GFX_RGB(0x9AA0AD), rest, 0, ac.clip.w - w1);
        }
    }
    /* Loading: a line growing under the toolbar, as far as the load has come. */
    if (b->load != NULL && (!b->load->done || b->load->phase < 3)) {
        const int span = cw * progress_of(b) / 1000;
        gfx_fill(c, 0, TABS_H + BAR_H - 2, span, 2, GFX_RGB(ui_accent));
    }

    /* What the address bar offers for what is typed. */
    if (b->addr_focus && bw->nsugg > 0) {
        const rect_t r = sugg_rect(w);
        gfx_rrect(c, r.x + 1, r.y + 3, r.w, r.h, 12, gfx_rgba(0x000000, 40));
        gfx_rrect(c, r.x, r.y, r.w, r.h, 12, GFX_RGB(0xFFFFFF));
        gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 12, GFX_RGB(0xD7DAE2));
        for (int k = 0; k < bw->nsugg; k++) {
            const int ry = r.y + 6 + k * SUGG_ROW;
            if (k == bw->sugg_pick || k == bw->sugg_hover) {
                gfx_rrect(c, r.x + 6, ry, r.w - 12, SUGG_ROW, 8, GFX_RGB(k == bw->sugg_pick ? 0xE8EEFB : 0xF2F3F6));
            }
            canvas_t sc = canvas_sub(c, r.x + 18, ry, r.w - 36, SUGG_ROW);
            if (bw->sugg[k].bookmark) {
                text_draw(&sc, face_regular, 13, 0, 17, GFX_RGB(0xF5A623), "\xE2\x98\x85");
            }
            const int ox = bw->sugg[k].bookmark ? 18 : 0;
            text_draw_ex(&sc, face_bold, 13, ox, 17, GFX_RGB(0x1D2027), bw->sugg[k].title[0] != '\0' ? bw->sugg[k].title : bw->sugg[k].url, 0, r.w - 40 - ox);
            text_draw_ex(&sc, face_regular, 12, ox, 33, GFX_RGB(0x6C7180), bw->sugg[k].url, 0, r.w - 40 - ox);
        }
    }

    /* At the foot: where a link goes, a notice, a download's progress. */
    int foot_x = 8;
    if (p != NULL && b->hover_link >= 0 && b->hover_link < p->nlinks && b->drop == NULL) {
        char url[URL_MAX];
        if (web_resolve(p->doc.base, p->links[b->hover_link].href, url, sizeof(url))) {
            const int tw = text_width(face_regular, 12, url) + 20;
            const int ww = tw < cw / 2 ? tw : cw / 2;
            gfx_rrect(c, 8, ch - 30, ww, 22, 8, gfx_rgba(0x1D2027, 225));
            canvas_t sc = canvas_sub(c, 18, ch - 30, ww - 20, 22);
            text_draw_ex(&sc, face_regular, 12, 0, 15, GFX_RGB(0xFFFFFF), url, 0, ww - 20);
            foot_x += ww + 8;
        }
    }
    const uint64_t now = timer_now_ns() / 1000000;
    if (b->notice[0] != '\0' && now < b->notice_until) {
        const int tw = text_width(face_regular, 12, b->notice) + 24;
        gfx_rrect(c, foot_x, ch - 30, tw, 22, 8, gfx_rgba(0x1D2027, 225));
        text_draw(c, face_regular, 12, foot_x + 12, ch - 15, GFX_RGB(0xFFFFFF), b->notice);
    }
    for (int i = 0; i < web_download_count() && i < 1; i++) {
        download_t *d = web_download_get(i);
        if (d == NULL || (d->state != DL_RUNNING && now > d->t1 + 5000)) {
            continue;
        }
        char line[200], got[24];
        if (d->got >= 1024 * 1024) {
            ksnprintf(got, sizeof(got), "%llu.%llu MB", (unsigned long long)(d->got >> 20), (unsigned long long)((d->got & 0xFFFFF) * 10 >> 20));
        } else {
            ksnprintf(got, sizeof(got), "%llu KB", (unsigned long long)(d->got >> 10));
        }
        if (d->state == DL_RUNNING && d->total > 0) {
            ksnprintf(line, sizeof(line), "%.40s  %d%%  %s", d->name, (int)(d->got * 100 / d->total), got);
        } else if (d->state == DL_RUNNING) {
            ksnprintf(line, sizeof(line), "%.40s  %s", d->name, got);
        } else {
            ksnprintf(line, sizeof(line), "%.40s  %s", d->name, d->state == DL_DONE ? "downloaded" : d->state == DL_STOPPED ? "stopped" : "failed");
        }
        const int tw = text_width(face_regular, 12, line) + 40;
        const int x  = cw - 20 - tw;
        gfx_rrect(c, x, ch - 34, tw, 26, 9, gfx_rgba(0x1D2027, 230));
        ui_glyph(c, GLYPH_SAVE, x + 14, ch - 21, 11, GFX_RGB(0xFFFFFF));
        text_draw(c, face_regular, 12, x + 28, ch - 17, GFX_RGB(0xFFFFFF), line);
        if (d->state == DL_RUNNING && d->total > 0) {
            gfx_fill(c, x + 10, ch - 11, (int)((uint64_t)(tw - 20) * d->got / d->total), 2, GFX_RGB(ui_accent));
        }
    }
}

static void w_draw(window_t *w, canvas_t *c)
{
    const web_t   *b    = W(w);
    struct script *held = web_script_lock(b != NULL ? b->page : NULL); /* Scripts: the page holds still while it is drawn */
    draw_window(w, c);
    web_script_unlock(held);
}

/* -- input ---------------------------------------------------------------------------------------------- */

static void scroll_to(window_t *w, int s)
{
    web_t    *b   = W(w);
    const int max = b->page != NULL && b->page->height > page_h(w) ? b->page->height - page_h(w) : 0;
    s             = s < 0 ? 0 : s > max ? max : s;
    if (s != b->scroll) {
        b->scroll = s;
        gui_redraw(w);
    }
}

static int link_url(const web_t *b, int link, char *out, size_t cap)
{
    if (b->page == NULL || link < 0 || link >= b->page->nlinks) {
        return 0;
    }
    return web_resolve(b->page->doc.base, b->page->links[link].href, out, cap);
}

/* A link followed: here, in a tab of its own, or as a download. */
static void follow(window_t *w, int link, int new_tab)
{
    web_t *b = W(w);
    if (b->page == NULL || link < 0 || link >= b->page->nlinks) {
        return;
    }
    const char   *href = b->page->links[link].href;
    const node_t *a    = b->page->links[link].node;
    if (href[0] == '#' && !new_tab) {
        if (!scroll_to_anchor(w, href + 1) && href[1] == '\0') {
            scroll_to(w, 0);
        }
        return;
    }
    if (strncmp(href, "javascript:", 11) == 0) {
        return;
    }
    if (strncmp(href, "mailto:", 7) == 0 || strncmp(href, "tel:", 4) == 0) {
        notice(b, "Web does not send mail or make calls: the address is copied.");
        nysh_set_clipboard(href, strlen(href));
        return;
    }
    char url[URL_MAX], site[URL_MAX];
    if (!web_resolve(b->page->doc.base, href, url, sizeof(url))) {
        return;
    }
    ksnprintf(site, sizeof(site), "%s", b->url);
    if (a != NULL && node_attr(a, "download") != NULL) {
        web_download_start(url, site);
        notice(b, "Downloading into ~/Downloads.");
        return;
    }
    const char *target = a != NULL ? node_attr(a, "target") : NULL;
    const go_t  g      = { .url = url, .site = site };
    const char *frag   = strchr(href, '#');
    if (new_tab || (target != NULL && eq_ci(target, "_blank"))) {
        const int at = tab_open_go(w, &g, !new_tab);
        if (at >= 0 && frag != NULL) {
            ksnprintf(BW(w)->tab[at]->want_anchor, sizeof(BW(w)->tab[at]->want_anchor), "%s", frag + 1);
        }
        return;
    }
    navigate_ex(w, &g, 1);
    if (frag != NULL) {
        ksnprintf(b->want_anchor, sizeof(b->want_anchor), "%s", frag + 1);
    }
}

static int btn_at(const window_t *w, int x, int y)
{
    for (int k = B_BACK; k <= B_ADDR; k++) {
        if (rect_contains(btn_rect(w, k), x, y)) {
            return k;
        }
    }
    return B_NONE;
}

static void suggest(window_t *w)
{
    bw_t  *bw = BW(w);
    web_t *b  = W(w);
    bw->nsugg      = b->addr_focus && b->addr[0] != '\0' && b->addr_caret == b->addr_anchor ? web_suggest(b->addr, bw->sugg, SUGGEST_MAX) : 0;
    bw->sugg_pick  = -1;
    bw->sugg_hover = -1;
}

static void press(window_t *w, int k)
{
    web_t *b = W(w);
    switch (k) {
    case B_BACK: history_go(w, 0); break;
    case B_FWD: history_go(w, 1); break;
    case B_RELOAD:
        if (b->load != NULL && !b->load->done) {
            stop(w);
        } else {
            reload(w);
        }
        break;
    case B_HOME: navigate(w, HOME, 1); break;
    case B_ADDR:
        b->addr_focus = 1;
        set_addr(b, b->url);
        b->addr_anchor = 0; /* all of it, to be typed over */
        if (b->page != NULL) {
            b->page->focus = NULL;
        }
        BW(w)->find_typing = 0;
        BW(w)->nsugg       = 0;
        break;
    default: break;
    }
    gui_redraw(w);
}

/* What is under the pointer in the tabs and the star: 1 if any changed. */
static int chrome_hover(window_t *w, int x, int y)
{
    bw_t     *bw  = BW(w);
    const int was = bw->hover_tab * 1000 + bw->hover_close * 10 + bw->hover_plus * 3 + bw->hover_star;
    bw->hover_tab = bw->hover_close = -1;
    bw->hover_plus = bw->hover_star = 0;
    if (y >= 0 && y < TABS_H) {
        for (int i = 0; i < bw->n; i++) {
            const rect_t r = tab_rect(w, i);
            if (rect_contains(r, x, y)) {
                bw->hover_tab   = i;
                bw->hover_close = rect_contains(tab_close_rect(r), x, y) ? i : -1;
            }
        }
        bw->hover_plus = bw->n < TABS_MAX && rect_contains(plus_rect(w), x, y);
    }
    bw->hover_star = rect_contains(star_rect(w), x, y);
    return was != bw->hover_tab * 1000 + bw->hover_close * 10 + bw->hover_plus * 3 + bw->hover_star;
}

static void open_find(window_t *w)
{
    bw_t *bw         = BW(w);
    bw->find         = 1;
    bw->find_typing  = 1;
    bw->q_anchor     = 0;
    bw->q_caret      = bw->qn;
    W(w)->addr_focus = 0;
    find_matches(w);
    show_match(w);
    gui_redraw(w);
}

static void find_step(window_t *w, int back)
{
    bw_t *bw = BW(w);
    if (bw->nmatch == 0) {
        return;
    }
    bw->match = (bw->match + (back ? bw->nmatch - 1 : 1)) % bw->nmatch;
    show_match(w);
    gui_redraw(w);
}

/* -- zoom -- */

static void restyle(window_t *w, web_t *b)
{
    page_t *p = b->page;
    if (p == NULL || p->css == NULL) {
        return;
    }
    p->zoom = b->zoom;
    css_set_zoom(p->css, b->zoom);
    css_set_viewport(p->css, page_w(w) * 100 / (b->zoom > 0 ? b->zoom : 100));
    css_apply(p->css, &p->doc);
    b->relayout       = 1;
    b->last_layout_ms = 0;
    (void)w;
}

static void zoom_to(window_t *w, int z)
{
    static const int steps[] = { 30, 50, 67, 80, 90, 100, 110, 125, 150, 175, 200, 250, 300 };
    web_t           *b       = W(w);
    if (z < 0) {
        /* -1 smaller, -2 larger: the next step. */
        int at = 0;
        while (at + 1 < (int)(sizeof(steps) / sizeof(steps[0])) && steps[at] < b->zoom) {
            at++;
        }
        if (z == -1) {
            at = steps[at] >= b->zoom && at > 0 ? at - 1 : at;
        } else {
            at = steps[at] <= b->zoom && at + 1 < (int)(sizeof(steps) / sizeof(steps[0])) ? at + 1 : at;
        }
        z = steps[at];
    }
    if (z == b->zoom) {
        return;
    }
    const int top_frac = b->page != NULL && b->page->height > 0 ? (int)((int64_t)b->scroll * 10000 / b->page->height) : 0;
    b->zoom            = z;
    web_zoom_keep(b->url, z);
    restyle(w, b);
    b->want_scroll = -1 - top_frac; /* as far down, in proportion, once laid out */
    char t[48];
    ksnprintf(t, sizeof(t), "Zoom %d%%", z);
    notice(b, t);
    gui_redraw(w);
}

/* -- the context menu -- */

enum { M_OPEN_TAB = 1, M_COPY_LINK, M_OPEN_IMAGE, M_SAVE_IMAGE, M_COPY_IMAGE, M_COPY, M_SEARCH, M_BACK, M_FWD,
       M_RELOAD, M_SELECT_ALL, M_SOURCE, M_READER, M_SAVE_PAGE, M_CUT, M_PASTE, M_FIELD_ALL, M_SAVE_LINK,
       M_COPY_FIELD };

static int field_edit(window_t *w, const gui_event_t *e);

static void pick(window_t *w, int id);

static void menu_pick(void *ctx, int id)
{
    window_t *w = ctx;
    if (w == NULL || BW(w) == NULL || W(w) == NULL) {
        return;
    }
    struct script *held = web_script_lock(W(w)->page); /* Scripts: the page holds still */
    pick(w, id);
    web_script_unlock(held);
}

static void pick(window_t *w, int id)
{
    bw_t  *bw = BW(w);
    web_t *b  = W(w);
    switch (id) {
    case M_OPEN_TAB: {
        const go_t g = { .url = bw->menu_link, .site = b->url };
        tab_open_go(w, &g, 0);
        break;
    }
    case M_COPY_LINK: nysh_set_clipboard(bw->menu_link, strlen(bw->menu_link)); notice(b, "The link is copied."); break;
    case M_SAVE_LINK: web_download_start(bw->menu_link, b->url); notice(b, "Downloading into ~/Downloads."); break;
    case M_OPEN_IMAGE: tab_open(w, bw->menu_image, 1); break;
    case M_SAVE_IMAGE: web_download_start(bw->menu_image, b->url); notice(b, "Saving into ~/Downloads."); break;
    case M_COPY_IMAGE: nysh_set_clipboard(bw->menu_image, strlen(bw->menu_image)); notice(b, "The address is copied."); break;
    case M_COPY: copy_selection(w); break;
    case M_SEARCH: {
        size_t n;
        char  *t = selected_text(b, &n);
        if (t != NULL) {
            for (size_t i = 0; i < n; i++) {
                t[i] = t[i] == '\n' ? ' ' : t[i];
            }
            if (n > 200) {
                t[200] = '\0';
            }
            char url[URL_MAX];
            ksnprintf(url, sizeof(url), "%s", t);
            kfree(t);
            const int at = tab_open(w, HOME, 1);
            if (at >= 0) {
                go_typed(w, url);
            }
        }
        break;
    }
    case M_BACK: history_go(w, 0); break;
    case M_FWD: history_go(w, 1); break;
    case M_RELOAD: reload(w); break;
    case M_SELECT_ALL: select_all(b); break;
    case M_SOURCE: {
        char url[URL_MAX];
        ksnprintf(url, sizeof(url), "view-source:%s", b->url);
        tab_open(w, url, 1);
        break;
    }
    case M_READER: {
        size_t len;
        char  *h = web_reader_page(b->page, b->url, &len);
        if (h == NULL) {
            notice(b, "There is no article on this page to read alone.");
            break;
        }
        /* Kept as a data: page of its own, in a new tab. */
        const size_t cap = len * 3 + 64;
        char        *u   = kmalloc(cap);
        if (u != NULL) {
            size_t o = (size_t)ksnprintf(u, cap, "data:text/html;charset=utf-8,");
            static const char hex[] = "0123456789ABCDEF";
            for (size_t i = 0; i < len && o + 4 < cap; i++) {
                const uint8_t ch = (uint8_t)h[i];
                if (ch == '%' || ch == '#' || ch < 0x20) {
                    u[o++] = '%', u[o++] = hex[ch >> 4], u[o++] = hex[ch & 15];
                } else {
                    u[o++] = (char)ch;
                }
            }
            u[o] = '\0';
            tab_open(w, u, 1);
            kfree(u);
        }
        kfree(h);
        break;
    }
    case M_SAVE_PAGE: web_download_start(b->url, NULL); notice(b, "Saving the page into ~/Downloads."); break;
    case M_CUT:
    case M_PASTE:
    case M_COPY_FIELD:
    case M_FIELD_ALL: {
        const gui_event_t e = { .type = GUI_KEY,
                                .key  = (uint16_t)(id == M_CUT ? 0x18 : id == M_PASTE ? 0x16 : id == M_COPY_FIELD ? 0x03 : 0x01) };
        field_edit(w, &e);
        break;
    }
    default: break;
    }
    gui_redraw(w);
}

static void context_menu(window_t *w, int x, int y)
{
    bw_t  *bw = BW(w);
    web_t *b  = W(w);
    page_t *p = b->page;
    menu_item_t items[16];
    int         n = 0;
    bw->menu_link[0] = bw->menu_image[0] = '\0';
    const int top = page_top(w);
    node_t   *f   = NULL;
    const int link = p != NULL && y >= top ? layout_hit(p, x, y - top + b->scroll, &f) : -1;
    if (f != NULL && text_kind(f)) {
        if (p->focus != f) {
            focus_field(w, f);
        }
        items[n++] = (menu_item_t){ "Cut", M_CUT, b->caret == b->anchor ? MENU_DISABLED : 0 };
        items[n++] = (menu_item_t){ "Copy", M_COPY_FIELD, b->caret == b->anchor ? MENU_DISABLED : 0 };
        items[n++] = (menu_item_t){ "Paste", M_PASTE, 0 };
        items[n++] = (menu_item_t){ NULL, 0, MENU_SEPARATOR };
        items[n++] = (menu_item_t){ "Select All", M_FIELD_ALL, 0 };
    } else {
        if (link >= 0 && link_url(b, link, bw->menu_link, sizeof(bw->menu_link))) {
            items[n++] = (menu_item_t){ "Open Link in New Tab", M_OPEN_TAB, 0 };
            items[n++] = (menu_item_t){ "Copy Link Address", M_COPY_LINK, 0 };
            items[n++] = (menu_item_t){ "Download Linked File", M_SAVE_LINK, 0 };
            items[n++] = (menu_item_t){ NULL, 0, MENU_SEPARATOR };
        }
        if (p != NULL && y >= top) {
            for (int i = p->nitems - 1; i >= 0; i--) {
                const item_t *it = &p->items[i];
                const int     py = y - top + b->scroll;
                if (it->kind == IT_IMAGE && x >= it->x && x < it->x + it->w && py >= it->y && py < it->y + it->h) {
                    for (int k = 0; b->load != NULL && k < b->load->nwant; k++) {
                        if (b->load->want[k].node == it->node) {
                            ksnprintf(bw->menu_image, sizeof(bw->menu_image), "%s", b->load->want[k].url);
                        }
                    }
                    if (bw->menu_image[0] == '\0' && it->node != NULL) {
                        char src[URL_MAX];
                        if (picture_source(it->node, it->w, src, sizeof(src))) {
                            web_resolve(p->doc.base, src, bw->menu_image, sizeof(bw->menu_image));
                        }
                    }
                    break;
                }
            }
        }
        if (bw->menu_image[0] != '\0') {
            items[n++] = (menu_item_t){ "Open Image in New Tab", M_OPEN_IMAGE, 0 };
            items[n++] = (menu_item_t){ "Save Image", M_SAVE_IMAGE, 0 };
            items[n++] = (menu_item_t){ "Copy Image Address", M_COPY_IMAGE, 0 };
            items[n++] = (menu_item_t){ NULL, 0, MENU_SEPARATOR };
        }
        if (b->sel) {
            items[n++] = (menu_item_t){ "Copy", M_COPY, 0 };
            items[n++] = (menu_item_t){ "Search the Web for It", M_SEARCH, 0 };
            items[n++] = (menu_item_t){ NULL, 0, MENU_SEPARATOR };
        }
        if (n == 0) {
            items[n++] = (menu_item_t){ "Back", M_BACK, b->nback > 0 ? 0 : MENU_DISABLED };
            items[n++] = (menu_item_t){ "Forward", M_FWD, b->nfwd > 0 ? 0 : MENU_DISABLED };
            items[n++] = (menu_item_t){ "Reload", M_RELOAD, 0 };
            items[n++] = (menu_item_t){ NULL, 0, MENU_SEPARATOR };
        }
        items[n++] = (menu_item_t){ "Select All", M_SELECT_ALL, 0 };
        items[n++] = (menu_item_t){ "Reader View", M_READER, p != NULL ? 0 : MENU_DISABLED };
        items[n++] = (menu_item_t){ "Save Page", M_SAVE_PAGE, strncmp(b->url, "http", 4) == 0 ? 0 : MENU_DISABLED };
        items[n++] = (menu_item_t){ "View Page Source", M_SOURCE, strncmp(b->url, "http", 4) == 0 ? 0 : MENU_DISABLED };
    }
    menu_open(w->frame.x + x, w->frame.y + TITLE_H + y, items, n, menu_pick, w);
}

/* What control is at (px, py) of the page: a field, or the <button> that
 * what is there is inside - a button is a box of its own, not a field item. */
static node_t *control_at(const page_t *p, int px, int py, int *link)
{
    node_t *f = NULL;
    *link     = layout_hit(p, px, py, &f);
    if (f == NULL) {
        for (node_t *a = layout_node_at(p, px, py); a != NULL; a = a->parent) {
            if (a->tag == TAG_BUTTON) {
                f = a;
                break;
            }
            if (a->tag == TAG_A && node_attr(a, "href") != NULL) {
                break;
            }
        }
    }
    return f;
}

/* -- keys -- */

/* A key into the focused text field: 1 if it was the field's. */
static int field_edit(window_t *w, const gui_event_t *e)
{
    web_t  *b = W(w);
    page_t *p = b->page;
    if (p == NULL || p->focus == NULL || !text_kind(p->focus)) {
        return 0;
    }
    node_t *n = p->focus;
    char   *v = field_value(p, n);
    if (v == NULL) {
        return 0;
    }
    const int k    = e->key;
    const int area = field_kind(n) == FK_AREA;
    if (k == '\n' && !area) {
        if (!tell_key(w, e)) {
            submit(w, n); /* Scripts: with them, they send it if they let it */
        }
        return 1;
    }
    if (k == 0x1B) {
        p->focus = NULL;
        gui_redraw(w);
        return 1;
    }
    if (area && (k == KEY_UP || k == KEY_DOWN)) {
        area_updown(p, b, k == KEY_DOWN, (e->mods & MOD_SHIFT) != 0);
        keep_caret(b);
        gui_redraw(w);
        return 1;
    }
    if (!area && (k == KEY_UP || k == KEY_DOWN)) {
        b->caret = k == KEY_UP ? 0 : (int)strlen(v);
        if (!(e->mods & MOD_SHIFT)) {
            b->anchor = b->caret;
        }
        keep_caret(b);
        gui_redraw(w);
        return 1;
    }
    int max = 0;
    for (const char *m = node_attr(n, "maxlength"); m != NULL && *m >= '0' && *m <= '9' && max < 1000000; m++) {
        max = max * 10 + (*m - '0');
    }
    edit_t    ed  = { v, field_cap(n), &b->caret, &b->anchor, area, read_only(n), is_password(n), max > 0 ? max : 0 };
    int       changed;
    if (!edit_key(&ed, e, &changed)) {
        return 0;
    }
    tell_key(w, e); /* Scripts: typed in first, then told - their input event sees the new value */
    if (changed) {
        field_changed(w, n, 0);
    }
    keep_caret(b);
    gui_redraw(w);
    return 1;
}

/* Tab and Shift+Tab: the next field that takes focus, in the page's order. */
static void focus_step(window_t *w, int back)
{
    web_t  *b = W(w);
    page_t *p = b->page;
    if (p == NULL) {
        return;
    }
    int cur = p->focus != NULL ? item_of_field(p, p->focus) : -1;
    int pick = -1;
    for (int step = 0; step < p->nitems; step++) {
        int i;
        if (back) {
            i = cur < 0 ? p->nitems - 1 - step : cur - 1 - step;
            if (i < 0) {
                i += p->nitems;
            }
        } else {
            i = cur < 0 ? step : (cur + 1 + step) % p->nitems;
        }
        const item_t *it = &p->items[i];
        if (it->kind == IT_FIELD && it->field != p->focus && !disabled(it->field) && field_kind(it->field) != FK_HIDDEN) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        return;
    }
    node_t *n = p->items[pick].field;
    if (text_kind(n)) {
        focus_field(w, n);
        b->anchor = 0; /* all of it, as browsers select a field Tab arrives at */
    } else {
        focus_field(w, NULL);
        p->focus = n;
    }
    scroll_into_view(w, n);
    gui_redraw(w);
}

/* A control pressed - by a click, Space or Enter. */
static void activate(window_t *w, node_t *f, int by_key)
{
    web_t    *b = W(w);
    page_t   *p = b->page;
    const int k = field_kind(f);
    if (disabled(f)) {
        return;
    }
    switch (k) {
    case FK_CHECK:
        set_checked(p, f, !is_checked(f));
        field_changed(w, f, 1);
        break;
    case FK_RADIO: {
        /* One of a group: the others of its name in its form let go. */
        const char *name = node_attr(f, "name");
        node_t     *form = form_of(p, f);
        for (int i = 0; i < p->nitems && name != NULL; i++) {
            node_t *o = p->items[i].kind == IT_FIELD ? p->items[i].field : NULL;
            if (o != NULL && o != f && field_kind(o) == FK_RADIO && node_attr(o, "name") != NULL &&
                strcmp(node_attr(o, "name"), name) == 0 && form_of(p, o) == form) {
                set_checked(p, o, 0);
            }
        }
        set_checked(p, f, 1);
        field_changed(w, f, 1);
        break;
    }
    case FK_SELECT:
        b->drop = f;
        {
            node_t   *rows[DROP_MAX];
            const int n      = drop_rows(f, rows, DROP_MAX);
            node_t   *chosen = select_chosen(f);
            b->drop_hover    = 0;
            for (int i = 0; i < n; i++) {
                if (rows[i] == chosen) {
                    b->drop_hover = i;
                }
            }
            b->drop_scroll = b->drop_hover >= DROP_ROWS ? b->drop_hover - DROP_ROWS / 2 : 0;
            b->drop_scroll = b->drop_scroll > n - DROP_ROWS ? (n - DROP_ROWS > 0 ? n - DROP_ROWS : 0) : b->drop_scroll;
        }
        break;
    case FK_SUBMIT:
    case FK_IMAGE: submit(w, f); return;
    case FK_RESET: {
        node_t *form = form_of(p, f);
        if (form != NULL) {
            each_control(p, p->doc.root, form, reset_fn, NULL, 0);
        }
        break;
    }
    case FK_TEXT:
    case FK_AREA:
    case FK_FILE:
        if (!by_key) {
            focus_field(w, f);
        }
        break;
    default: break;
    }
    if (k != FK_TEXT && k != FK_AREA && k != FK_FILE) {
        p->focus = f;
    }
    gui_redraw(w);
}

/* A control pressed - by a click at (x, y) in the page, Space or Enter -
 * with the page's scripts told. A box is ticked or a list opened here
 * first; a button's work (a form sent, reset) is theirs to do or forbid
 * when the page has scripts, and done here when it has none. */
static void press_control(window_t *w, node_t *f, int x, int y, int by_key)
{
    page_t   *p = W(w)->page;
    const int k = field_kind(f);
    if (p == NULL || f == NULL || disabled(f)) {
        return;
    }
    if (x < 0) {
        const int i = item_of_field(p, f);
        x = i >= 0 ? p->items[i].x + p->items[i].w / 2 : 0;
        y = i >= 0 ? p->items[i].y + p->items[i].h / 2 : 0;
    }
    const int mods = (int)input_modifiers();
    if (k != FK_SUBMIT && k != FK_IMAGE && k != FK_RESET && k != FK_BUTTON) {
        activate(w, f, by_key);
        web_script_click(p, x, y, f, -1, mods);
        return;
    }
    if (!web_script_click(p, x, y, f, -1, mods)) {
        activate(w, f, by_key);
    }
}

/* A click in a <label>: its field, as if clicked. */
static node_t *label_target(page_t *p, node_t *n)
{
    for (node_t *a = n; a != NULL; a = a->parent) {
        if (a->tag == TAG_LABEL) {
            const char *fid = node_attr(a, "for");
            if (fid != NULL && p->doc.root != NULL) {
                node_t *t = find_id(p->doc.root, fid, 0);
                return t != NULL && is_control(t) ? t : NULL;
            }
            /* The first control inside it. */
            const node_t *stack[64];
            int           depth = 0;
            for (node_t *c = a->first; c != NULL || depth > 0;) {
                if (c == NULL) {
                    c = (node_t *)stack[--depth]->next;
                    continue;
                }
                if (c->type == NODE_ELEMENT && is_control(c)) {
                    return c;
                }
                if (c->first != NULL && depth < 64) {
                    stack[depth++] = c;
                    c              = c->first;
                    continue;
                }
                c = c->next;
            }
            return NULL;
        }
        if (a->tag == TAG_A || a->tag == TAG_BUTTON) {
            return NULL;
        }
    }
    return NULL;
}

/* n is in a <details>' <summary>. */
static int in_summary(const node_t *n)
{
    for (const node_t *a = n; a != NULL; a = a->parent) {
        if (a->tag == TAG_SUMMARY && a->parent != NULL && a->parent->tag == TAG_DETAILS) {
            return 1;
        }
    }
    return 0;
}

/* A click on a <summary>: its <details> opened or closed. */
static int toggle_details(window_t *w, page_t *p, node_t *n)
{
    for (node_t *a = n; a != NULL; a = a->parent) {
        if (a->tag == TAG_SUMMARY && a->parent != NULL && a->parent->tag == TAG_DETAILS) {
            node_t *d = a->parent;
            for (attr_t **at = &d->attrs; *at != NULL; at = &(*at)->next) {
                if (strcmp((*at)->name, "open") == 0) {
                    *at = (*at)->next; /* closed */
                    W(w)->relayout = 1;
                    W(w)->last_layout_ms = 0;
                    return 1;
                }
            }
            attr_t *o = arena_alloc(&p->arena, sizeof(attr_t));
            if (o != NULL) {
                o->name  = "open";
                o->value = "";
                o->next  = d->attrs;
                d->attrs = o;
            }
            W(w)->relayout       = 1;
            W(w)->last_layout_ms = 0;
            return 1;
        }
    }
    return 0;
}

static void drop_close(web_t *b)
{
    b->drop = NULL;
}

/* The open list's events: 1 if it took the event. */
static int drop_event(window_t *w, const gui_event_t *e)
{
    web_t *b = W(w);
    if (b->drop == NULL || b->page == NULL) {
        return 0;
    }
    node_t   *rows[DROP_MAX];
    const int n = drop_rows(b->drop, rows, DROP_MAX);
    const rect_t r = drop_rect(w, n);
    const int row = rect_contains(r, e->x, e->y) && e->y >= r.y + 4 ? b->drop_scroll + (e->y - r.y - 4) / DROP_ROW : -1;
    switch (e->type) {
    case GUI_MOUSE_MOVE:
        if (row >= 0 && row < n && row != b->drop_hover) {
            b->drop_hover = row;
            gui_redraw(w);
        }
        return 1;
    case GUI_MOUSE_DOWN:
        if (row >= 0 && row < n) {
            if (rows[row]->tag == TAG_OPTION && !option_disabled(rows[row])) {
                select_set(b->page, b->drop, rows[row]);
                field_changed(w, b->drop, 1);
                drop_close(b);
            }
        } else {
            drop_close(b);
        }
        gui_redraw(w);
        return 1;
    case GUI_MOUSE_UP: return row >= 0;
    case GUI_WHEEL:
        if (n > DROP_ROWS) {
            b->drop_scroll += e->wheel;
            b->drop_scroll = b->drop_scroll < 0 ? 0 : b->drop_scroll > n - DROP_ROWS ? n - DROP_ROWS : b->drop_scroll;
            gui_redraw(w);
        }
        return 1;
    case GUI_KEY: {
        const int k = e->key;
        if (k == 0x1B) {
            drop_close(b);
        } else if (k == KEY_UP || k == KEY_DOWN) {
            int h = b->drop_hover;
            for (int step = 0; step < n; step++) {
                h = k == KEY_DOWN ? (h + 1 < n ? h + 1 : h) : (h > 0 ? h - 1 : 0);
                if (rows[h]->tag == TAG_OPTION && !option_disabled(rows[h])) {
                    break;
                }
            }
            b->drop_hover = h;
            if (h < b->drop_scroll) {
                b->drop_scroll = h;
            } else if (h >= b->drop_scroll + DROP_ROWS) {
                b->drop_scroll = h - DROP_ROWS + 1;
            }
        } else if (k == '\n' || k == ' ') {
            if (b->drop_hover >= 0 && b->drop_hover < n && rows[b->drop_hover]->tag == TAG_OPTION) {
                select_set(b->page, b->drop, rows[b->drop_hover]);
                field_changed(w, b->drop, 1);
            }
            drop_close(b);
        }
        gui_redraw(w);
        return 1;
    }
    default: return 0;
    }
}

/* Up and down on a focused <select> that is not open: the next option. */
static void select_step(window_t *w, node_t *sel, int down)
{
    page_t *p   = W(w)->page;
    node_t *cur = select_chosen(sel), *prev = NULL, *next = NULL, *op;
    int     seen = 0, guard = 0;
    for (op = option_after(sel, NULL); op != NULL && guard < 5000; op = option_after(sel, op), guard++) {
        if (option_disabled(op)) {
            continue;
        }
        if (seen && next == NULL) {
            next = op;
        }
        if (op == cur) {
            seen = 1;
        } else if (!seen) {
            prev = op;
        }
    }
    op = down ? next : prev;
    if (op != NULL) {
        select_set(p, sel, op);
        field_changed(w, sel, 1);
        gui_redraw(w);
    }
}

static void address_key(window_t *w, const gui_event_t *e)
{
    web_t    *b  = W(w);
    bw_t     *bw = BW(w);
    const int k  = e->key;
    if (k == '\n') {
        char typed[URL_MAX];
        if (bw->nsugg > 0 && bw->sugg_pick >= 0) {
            ksnprintf(typed, sizeof(typed), "%s", bw->sugg[bw->sugg_pick].url);
        } else {
            ksnprintf(typed, sizeof(typed), "%s", b->addr);
        }
        b->addr_focus = 0;
        bw->nsugg     = 0;
        go_typed(w, typed);
        return;
    }
    if (k == 0x1B) {
        if (bw->nsugg > 0) {
            bw->nsugg = 0;
        } else {
            b->addr_focus = 0;
            set_addr(b, b->url);
        }
        gui_redraw(w);
        return;
    }
    if ((k == KEY_DOWN || k == KEY_UP) && bw->nsugg > 0) {
        bw->sugg_pick = k == KEY_DOWN ? (bw->sugg_pick + 1 < bw->nsugg ? bw->sugg_pick + 1 : bw->nsugg - 1)
                                      : (bw->sugg_pick > 0 ? bw->sugg_pick - 1 : -1);
        gui_redraw(w);
        return;
    }
    edit_t ed = { b->addr, (int)sizeof(b->addr), &b->addr_caret, &b->addr_anchor, 0, 0, 0, 0 };
    int    changed;
    if (edit_key(&ed, e, &changed) && changed) {
        suggest(w);
    }
    gui_redraw(w);
}

static void find_key(window_t *w, const gui_event_t *e)
{
    bw_t     *bw = BW(w);
    const int k  = e->key;
    if (k == 0x1B) {
        bw->find = 0, bw->find_typing = 0;
    } else if (k == '\n') {
        find_step(w, (e->mods & MOD_SHIFT) != 0);
    } else {
        edit_t ed = { bw->q, (int)sizeof(bw->q), &bw->q_caret, &bw->q_anchor, 0, 0, 0, 0 };
        int    changed;
        if (edit_key(&ed, e, &changed) && changed) {
            bw->qn    = (int)strlen(bw->q);
            bw->match = 0;
            find_matches(w);
            show_match(w);
        }
    }
    gui_redraw(w);
}

static void on_event(window_t *w, const gui_event_t *e)
{
    bw_t     *bw  = BW(w);
    web_t    *b   = W(w);
    page_t   *p   = b->page;
    const int top = page_top(w);
    if (drop_event(w, e)) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        chrome_hover(w, e->x, e->y);
        /* The suggestions under the address bar. */
        if (b->addr_focus && bw->nsugg > 0 && rect_contains(sugg_rect(w), e->x, e->y)) {
            const int k = (e->y - sugg_rect(w).y - 6) / SUGG_ROW;
            if (k >= 0 && k < bw->nsugg) {
                char url[URL_MAX];
                ksnprintf(url, sizeof(url), "%s", bw->sugg[k].url);
                b->addr_focus = 0;
                bw->nsugg     = 0;
                navigate(w, url, 1);
            }
            break;
        }
        if (e->y < TABS_H) {
            if ((e->button & MOUSE_MIDDLE) && bw->hover_tab >= 0) {
                tab_close(w, bw->hover_tab);
            } else if (bw->hover_close >= 0) {
                tab_close(w, bw->hover_close);
            } else if (bw->hover_tab >= 0) {
                tab_switch(w, bw->hover_tab);
            } else if (bw->hover_plus) {
                tab_open(w, HOME, 1);
                press(w, B_ADDR);
            }
            gui_redraw(w);
            break;
        }
        if (bw->find && e->y >= TABS_H + BAR_H && e->y < TABS_H + BAR_H + FIND_H) {
            if (rect_contains(find_field_rect(w), e->x, e->y)) {
                bw->find_typing = 1;
                b->addr_focus   = 0;
            } else if (rect_contains(find_btn_rect(w, 0), e->x, e->y)) {
                find_step(w, 1);
            } else if (rect_contains(find_btn_rect(w, 1), e->x, e->y)) {
                find_step(w, 0);
            } else if (rect_contains(find_btn_rect(w, 2), e->x, e->y)) {
                bw->find = 0, bw->find_typing = 0;
            }
            gui_redraw(w);
            break;
        }
        if (e->y < TABS_H + BAR_H) {
            if (bw->hover_star && !b->addr_focus) {
                toggle_bookmark(w);
                gui_redraw(w);
                break;
            }
            if (!b->addr_focus && b->zoom != 100 && rect_contains(zoom_rect(w), e->x, e->y)) {
                zoom_to(w, 100);
                break;
            }
            const int k = btn_at(w, e->x, e->y);
            if (k == B_ADDR && b->addr_focus) {
                /* A click in the bar being edited: the caret there. */
                const rect_t a  = btn_rect(w, B_ADDR);
                b->addr_caret   = fit_at(face_regular, 14, b->addr, (int)strlen(b->addr), e->x - a.x - 16);
                b->addr_anchor  = (input_modifiers() & MOD_SHIFT) ? b->addr_anchor : b->addr_caret;
                if (e->clicks >= 2) {
                    b->addr_anchor = 0;
                    b->addr_caret  = (int)strlen(b->addr);
                }
                bw->nsugg = 0;
                gui_redraw(w);
                break;
            }
            press(w, k);
            if (k != B_ADDR) {
                b->addr_focus = 0;
            }
            break;
        }
        b->addr_focus   = 0;
        bw->find_typing = 0;
        bw->nsugg       = 0;
        if (p != NULL && p->height > page_h(w) && e->x >= w->content->w - 12) {
            b->dragging_bar = 1;
            b->drag_y0      = e->y;
            b->drag_scroll0 = b->scroll;
            break;
        }
        if (p == NULL) {
            break;
        }
        const int px = e->x, py = e->y - top + b->scroll;
        if (e->button & MOUSE_RIGHT) {
            context_menu(w, e->x, e->y);
            break;
        }
        int     link;
        node_t *f = control_at(p, px, py, &link);
        if (f != NULL && f->tag == TAG_BUTTON) {
            link = -1;
        }
        if (f == NULL && link < 0) {
            node_t *at = layout_node_at(p, px, py);
            node_t *lt = at != NULL ? label_target(p, at) : NULL;
            /* Scripts: a page with them works its labels and <details> itself (dom.js). */
            if ((lt != NULL && !text_kind(lt)) || (at != NULL && lt == NULL && in_summary(at))) {
                if (web_script_click(p, px, py, NULL, -1, (int)input_modifiers())) {
                    b->pressed = 0;
                    gui_redraw(w);
                    break;
                }
            }
            if (lt != NULL) {
                f = lt;
                if (!text_kind(lt)) {
                    activate(w, lt, 0);
                    break;
                }
            } else if (at != NULL && toggle_details(w, p, at)) {
                gui_redraw(w);
                break;
            }
        }
        if (f != NULL) {
            b->sel = 0;
            if (text_kind(f) && !disabled(f)) {
                if (p->focus != f) {
                    focus_field(w, f);
                }
                const int i = item_of_field(p, f);
                if (i >= 0) {
                    const item_t *it = &p->items[i];
                    b->caret         = field_point(p, f, it, px - it->x, py - it->y, b);
                    if (!(input_modifiers() & MOD_SHIFT)) {
                        b->anchor = b->caret;
                    }
                    if (e->clicks >= 2) {
                        /* A word, as in any text. */
                        const char *v = field_value(p, f);
                        int         s = b->caret, z = b->caret;
                        while (s > 0 && word_char(v[s - 1])) {
                            s--;
                        }
                        while (v[z] != '\0' && word_char(v[z])) {
                            z++;
                        }
                        b->anchor = s, b->caret = z;
                    }
                    b->field_drag = 1;
                }
                web_script_click(p, px, py, f, -1, (int)input_modifiers()); /* Scripts: focus and click */
                gui_redraw(w);
                break;
            }
            if (field_kind(f) == FK_SUBMIT || field_kind(f) == FK_BUTTON || field_kind(f) == FK_RESET || field_kind(f) == FK_IMAGE) {
                b->pressed_field = f; /* pressed on the way up, if still over it */
                gui_redraw(w);
                break;
            }
            press_control(w, f, px, py, 0);
            break;
        }
        /* Text: a selection begins, or a link is pressed. */
        if (p->focus != NULL) {
            p->focus = NULL;
        }
        b->pressed      = 1;
        b->press_x      = px;
        b->press_y      = py;
        b->selecting    = 0;
        b->pressed_link = link;
        if (e->clicks >= 2 && link < 0) {
            tpos_t at;
            if (text_at(p, px, py, &at)) {
                select_word(b, at);
                b->pressed = 0;
            }
        } else if (input_modifiers() & MOD_SHIFT && b->sel) {
            tpos_t at;
            if (text_at(p, px, py, &at)) {
                b->sel_b     = at;
                b->selecting = 1;
            }
        } else {
            b->sel = 0;
        }
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_UP:
        b->dragging_bar = 0;
        b->field_drag   = 0;
        if (b->pressed_field != NULL) {
            node_t *f = b->pressed_field;
            b->pressed_field = NULL;
            node_t *under = NULL;
            if (p != NULL && e->y >= top) {
                int l;
                under = control_at(p, e->x, e->y - top + b->scroll, &l);
            }
            if (under == f) {
                press_control(w, f, e->x, e->y - top + b->scroll, 0);
            }
            gui_redraw(w);
            break;
        }
        if (p != NULL && e->y >= top && b->pressed && !b->selecting) {
            node_t   *f;
            const int px = e->x, py = e->y - top + b->scroll;
            const int link = layout_hit(p, px, py, &f);
            const int mods = (int)input_modifiers() | ((e->button & MOUSE_MIDDLE) ? MOD_CTRL : 0);
            /* Scripts: a click, told the page's handlers; they follow its link themselves if they let it -
             * all but a download, which is the browser's. */
            const int to_file = link >= 0 && link == b->pressed_link && p->links[link].node != NULL &&
                                node_attr(p->links[link].node, "download") != NULL;
            const int scripted = !to_file && web_script_click(p, px, py, NULL, link == b->pressed_link ? link : -1, mods);
            if (!scripted && b->pressed_link >= 0 && link == b->pressed_link) {
                /* With Ctrl or the middle button: a tab of its own, behind. */
                follow(w, link, (e->button & MOUSE_MIDDLE) || (input_modifiers() & MOD_CTRL));
            }
        }
        b->pressed      = 0;
        b->selecting    = 0;
        b->pressed_link = -1;
        break;
    case GUI_MOUSE_MOVE: {
        if (b->dragging_bar && p != NULL) {
            const int track = page_h(w) - 8;
            scroll_to(w, b->drag_scroll0 + (e->y - b->drag_y0) * p->height / (track > 0 ? track : 1));
            break;
        }
        if (b->field_drag && p != NULL && p->focus != NULL && (e->buttons & MOUSE_LEFT)) {
            const int i = item_of_field(p, p->focus);
            if (i >= 0) {
                const item_t *it = &p->items[i];
                b->caret         = field_point(p, p->focus, it, e->x - it->x, e->y - top + b->scroll - it->y, b);
                keep_caret(b);
                gui_redraw(w);
            }
            break;
        }
        if (b->pressed && p != NULL && (e->buttons & MOUSE_LEFT)) {
            const int px = e->x, py = e->y - top + b->scroll;
            const int dx = px - b->press_x, dy = py - b->press_y;
            if (!b->selecting && dx * dx + dy * dy > 16) {
                tpos_t at;
                if (text_at(p, b->press_x, b->press_y, &at)) {
                    b->sel       = 1;
                    b->sel_a     = at;
                    b->sel_b     = at;
                    b->selecting = 1;
                }
            }
            if (b->selecting) {
                tpos_t at;
                if (text_at(p, px, py, &at)) {
                    b->sel_b = at;
                }
                /* Near the edges: the page moves under the pointer. */
                if (e->y < top + 12) {
                    scroll_to(w, b->scroll - 30);
                } else if (e->y > w->content->h - 12) {
                    scroll_to(w, b->scroll + 30);
                }
                gui_redraw(w);
                break;
            }
        }
        int link = -1;
        if (p != NULL && e->y >= top) {
            node_t *f;
            link = layout_hit(p, e->x, e->y - top + b->scroll, &f);
            if (f != NULL && text_kind(f)) {
                gui_set_cursor(CURSOR_TEXT);
            }
        }
        if (b->addr_focus && bw->nsugg > 0) {
            const rect_t r  = sugg_rect(w);
            const int    hv = rect_contains(r, e->x, e->y) ? (e->y - r.y - 6) / SUGG_ROW : -1;
            if (hv != bw->sugg_hover) {
                bw->sugg_hover = hv;
                gui_redraw(w);
            }
        }
        const int hb      = e->y >= TABS_H && e->y < TABS_H + BAR_H ? btn_at(w, e->x, e->y) : B_NONE;
        const int changed = chrome_hover(w, e->x, e->y);
        if (link != b->hover_link || hb != b->hover_btn || changed) {
            b->hover_link = link;
            b->hover_btn  = hb;
            gui_set_cursor(hb == B_ADDR ? CURSOR_TEXT : CURSOR_ARROW);
            gui_redraw(w);
        }
        break;
    }
    case GUI_LEAVE:
        if (chrome_hover(w, -1, -1) || b->hover_link >= 0 || b->hover_btn != B_NONE) {
            b->hover_link = -1;
            b->hover_btn  = B_NONE;
            gui_redraw(w);
        }
        break;
    case GUI_WHEEL: {
        /* Over a focused textarea that has more than it shows: the textarea. */
        if (p != NULL && p->focus != NULL && field_kind(p->focus) == FK_AREA) {
            const int i = item_of_field(p, p->focus);
            if (i >= 0) {
                const item_t *it = &p->items[i];
                const int     py = e->y - top + b->scroll;
                if (e->x >= it->x && e->x < it->x + it->w && py >= it->y && py < it->y + it->h) {
                    b->fsy += e->wheel * area_line_h(field_font(it)) * 2;
                    b->fsy = b->fsy < 0 ? 0 : b->fsy;
                    gui_redraw(w);
                    break;
                }
            }
        }
        if (input_modifiers() & MOD_CTRL) {
            zoom_to(w, e->wheel < 0 ? -2 : -1);
            break;
        }
        scroll_to(w, b->scroll + e->wheel * 60);
        break;
    }
    case GUI_KEY: {
        const uint16_t k    = e->key;
        const int      ctrl = (e->mods & MOD_CTRL) != 0;
        b->key_told         = -1;
        /* Ctrl and a letter comes as the letter's control code. */
        if (k == 0x14 || (ctrl && (k == 't' || k == 'T'))) {
            if ((e->mods & MOD_SHIFT) && bw->nclosed > 0) {
                char url[URL_MAX];
                ksnprintf(url, sizeof(url), "%s", bw->closed[--bw->nclosed]);
                tab_open(w, url, 1); /* the tab closed last, again */
                break;
            }
            tab_open(w, HOME, 1);
            press(w, B_ADDR);
            break;
        }
        if (k == 0x17 || (ctrl && (k == 'w' || k == 'W'))) {
            tab_close(w, bw->cur);
            break;
        }
        if (ctrl && (k == '\t' || k == KEY_SHIFT_TAB) && bw->n > 1) {
            tab_switch(w, (bw->cur + (k == '\t' && !(e->mods & MOD_SHIFT) ? 1 : bw->n - 1)) % bw->n);
            break;
        }
        if (k == 0x06 || (ctrl && (k == 'f' || k == 'F'))) {
            open_find(w);
            break;
        }
        if (k == 0x04 || (ctrl && (k == 'd' || k == 'D'))) {
            toggle_bookmark(w);
            gui_redraw(w);
            break;
        }
        if (k == 0x15) { /* Ctrl+U: the source */
            char url[URL_MAX];
            ksnprintf(url, sizeof(url), "view-source:%s", b->url);
            if (strncmp(b->url, "http", 4) == 0) {
                tab_open(w, url, 1);
            }
            break;
        }
        if (ctrl && (k == '=' || k == '+')) {
            zoom_to(w, -2);
            break;
        }
        if (ctrl && (k == '-' || k == '_')) {
            zoom_to(w, -1);
            break;
        }
        if (ctrl && k == '0') {
            zoom_to(w, 100);
            break;
        }
        if (k == KEY_F1 + 2) {
            find_step(w, (e->mods & MOD_SHIFT) != 0);
            break;
        }
        if (k == KEY_F1 + 11) {
            bw->console = !bw->console; /* Scripts: their console */
            gui_redraw(w);
            break;
        }
        if (bw->find && bw->find_typing) {
            find_key(w, e);
            break;
        }
        if (k == 0x1B && bw->find && !b->addr_focus) {
            bw->find = 0;
            gui_redraw(w);
            break;
        }
        if (k == 0x0C || k == KEY_F1 + 5 || (ctrl && (k == 'l' || k == 'L'))) {
            press(w, B_ADDR);
            break;
        }
        if ((e->mods & MOD_ALT) && k == KEY_LEFT) {
            history_go(w, 0);
            break;
        }
        if ((e->mods & MOD_ALT) && k == KEY_RIGHT) {
            history_go(w, 1);
            break;
        }
        if ((e->mods & MOD_ALT) && k == KEY_HOME) {
            navigate(w, HOME, 1);
            break;
        }
        if (k == KEY_F1 + 4 || k == 0x12) {
            reload(w);
            break;
        }
        if (b->addr_focus) {
            address_key(w, e);
            break;
        }
        if (p != NULL && p->focus != NULL) {
            if (k == '\t' || k == KEY_SHIFT_TAB) {
                focus_step(w, k == KEY_SHIFT_TAB);
                break;
            }
            if (field_edit(w, e)) {
                break;
            }
            /* A focused control that is not text. */
            const int fk = field_kind(p->focus);
            if (fk == FK_SELECT && (k == KEY_UP || k == KEY_DOWN)) {
                select_step(w, p->focus, k == KEY_DOWN);
                break;
            }
            if (k == ' ' || (k == '\n' && fk != FK_CHECK && fk != FK_RADIO)) {
                tell_key(w, e);
                press_control(w, p->focus, -1, -1, 1);
                break;
            }
            if (k == '\n') {
                if (!tell_key(w, e)) {
                    submit(w, p->focus);
                }
                break;
            }
            if (k == 0x1B) {
                p->focus = NULL;
                gui_redraw(w);
                break;
            }
        }
        if (k == '\t' || k == KEY_SHIFT_TAB) {
            focus_step(w, k == KEY_SHIFT_TAB);
            break;
        }
        if (k == 0x01) {
            select_all(b);
            gui_redraw(w);
            break;
        }
        if (k == 0x03) {
            copy_selection(w);
            gui_redraw(w);
            break;
        }
        if (k == 0x1B && b->load != NULL && !b->load->done) {
            stop(w);
            break;
        }
        tell_key(w, e); /* Scripts: the page's own keys */
        const int ph = page_h(w);
        switch (k) {
        case KEY_DOWN: scroll_to(w, b->scroll + 50); break;
        case KEY_UP: scroll_to(w, b->scroll - 50); break;
        case KEY_PGDN: case ' ': scroll_to(w, b->scroll + ph - 60); break;
        case KEY_PGUP: case KEY_SHIFT_PGUP: scroll_to(w, b->scroll - ph + 60); break;
        case KEY_SHIFT_PGDN: scroll_to(w, b->scroll + ph - 60); break;
        case KEY_HOME: scroll_to(w, 0); break;
        case KEY_END: scroll_to(w, 1 << 30); break;
        default: break;
        }
        break;
    }
    default: break;
    }
}

static void w_event(window_t *w, const gui_event_t *e)
{
    const web_t   *b    = W(w);
    struct script *held = web_script_lock(b != NULL ? b->page : NULL); /* Scripts: the page holds still while input changes it */
    on_event(w, e);
    web_script_unlock(held);
}

/* -- the tabs' work, every tick -------------------------------------------------------------------- */

static void adopt_images(window_t *w)
{
    web_t  *b = W(w);
    load_t *l = b->load;
    if (l == NULL || b->page == NULL || l->page != b->page) {
        return;
    }
    sched_preempt_disable();
    const int n = l->ngot, nf = l->nfailed;
    struct {
        node_t    *node;
        surface_t *s;
        char      *svg;
        size_t     svg_len;
    } got[IMAGES_MAX];
    node_t *failed[IMAGES_MAX];
    memcpy(got, l->got, sizeof(got[0]) * (size_t)n);
    memcpy(failed, l->failed, sizeof(node_t *) * (size_t)nf);
    l->ngot    = 0;
    l->nfailed = 0;
    sched_preempt_enable();
    page_t *p = b->page;
    for (int i = 0; i < n; i++) {
        int placed = 0;
        for (int k = 0; k < p->nimages && !placed; k++) {
            if (p->images[k].node == got[i].node && p->images[k].pixels == NULL) {
                p->images[k].pixels = got[i].s;
                if (got[i].svg != NULL && p->images[k].svg == NULL) {
                    p->images[k].svg       = got[i].svg;
                    p->images[k].svg_len   = got[i].svg_len;
                    p->images[k].svg_owned = 1;
                    got[i].svg             = NULL;
                }
                placed = 1;
            }
        }
        if (!placed) {
            surface_free(got[i].s);
        }
        kfree(got[i].svg);
    }
    for (int i = 0; i < nf; i++) {
        for (int k = 0; k < p->nimages; k++) {
            if (p->images[k].node == failed[i]) {
                p->images[k].failed = 1;
            }
        }
    }
    if (n > 0 || nf > 0) {
        b->relayout = 1;
    }
}

/* The page laid out again - pictures came, the width or the zoom changed,
 * a <details> opened - its place kept: the one entry point for that. */
static void relayout(window_t *w, int front)
{
    web_t         *b    = W(w);
    page_t        *p    = b->page;
    const uint64_t t0   = timer_now_ns();
    const int      old_h = p->height;
    const int      z     = p->zoom > 0 ? p->zoom : 100;
    if (p->css != NULL && css_set_viewport(p->css, page_w(w) * 100 / z)) {
        css_apply(p->css, &p->doc); /* a resize past one of the page's widths */
    }
    const uint64_t t1 = timer_now_ns();
    layout_page(p, page_w(w));
    const uint64_t ms = (timer_now_ns() - t0) / 1000000;
    if (ms > 60) {
        char line[200];
        ksnprintf(line, sizeof(line), "[web]   %.100s: styled in %llu ms, laid out in %llu ms, %d items\n", b->url,
                  (unsigned long long)((t1 - t0) / 1000000), (unsigned long long)((timer_now_ns() - t1) / 1000000),
                  p->nitems);
        serial_puts(line);
    }
    if (b->want_scroll < 0 && old_h > 0) {
        b->scroll      = (int)((int64_t)(-1 - b->want_scroll) * p->height / 10000);
        b->want_scroll = 0;
    }
    if (b->sel) {
        b->sel = 0; /* the items it named are new ones */
    }
    scroll_to(w, b->scroll);
    keep_caret(b);
    if (front) {
        find_matches(w);
    }
    gui_redraw(w);
}

/* Scripts: what the page's scripts ask of the browser (kernel/web/script.c), for the tab in front. */
static void script_requests(window_t *w)
{
    web_t    *b = W(w);
    page_t   *p = b->page;
    web_req_t r;
    for (int guard = 0; guard < 64 && p != NULL && b->page == p && web_script_request(p, &r); guard++) {
        switch (r.type) {
        case WREQ_NAVIGATE: {
            /* The same page, another place in it: scrolled to, not loaded again. */
            const char  *hash = strchr(r.url, '#');
            const size_t at   = hash != NULL ? (size_t)(hash - r.url) : strlen(r.url);
            const char  *mine = strchr(b->url, '#');
            const size_t ml   = mine != NULL ? (size_t)(mine - b->url) : strlen(b->url);
            if (hash != NULL && at == ml && strncmp(r.url, b->url, at) == 0) {
                if (!scroll_to_anchor(w, hash + 1) && hash[1] == '\0') {
                    scroll_to(w, 0);
                }
                break;
            }
            const go_t g = { .url = r.url, .site = b->url };
            navigate_ex(w, &g, 1);
            return;
        }
        case WREQ_NEW_TAB: {
            const go_t g = { .url = r.url, .site = b->url };
            tab_open_go(w, &g, 0);
            return;
        }
        case WREQ_SUBMIT: submit(w, r.node); break;
        case WREQ_SCROLL: scroll_to(w, r.y); break;
        case WREQ_TITLE: gui_set_title(w, p->doc.title[0] != '\0' ? p->doc.title : "Web"); gui_redraw(w); break;
        case WREQ_RELOAD: reload(w); return;
        case WREQ_BACK: history_go(w, 0); return;
        case WREQ_FORWARD: history_go(w, 1); return;
        case WREQ_FOCUS:
            if (r.node != NULL && text_kind(r.node)) {
                focus_field(w, r.node);
            } else {
                p->focus = r.node;
            }
            b->addr_focus = 0;
            gui_redraw(w);
            break;
        default: break;
        }
    }
    if (p != NULL && b->page == p && web_script_relaid(p)) {
        b->sel        = 0; /* the items it named are new ones */
        b->hover_link = -1;
        scroll_to(w, b->scroll);
        keep_caret(b);
        find_matches(w);
        gui_redraw(w);
    }
}

static void tick_tab(window_t *w, int front)
{
    web_t         *b    = W(w);
    load_t        *l    = b->load;
    struct script *held = web_script_lock(b->page); /* Scripts: the page holds still while it is ticked */
    if (l != NULL && l->done && !l->adopted) {
        sched_preempt_disable();
        l->adopted = 1;
        page_t *p  = l->page;
        sched_preempt_enable();
        if (p != NULL) {
            /* A page has come: it replaces the one shown. */
            free_page(b->page);
            web_script_unlock(held);
            held    = web_script_lock(p);
            b->page = p;
            web_script_attach(p, w);
            ksnprintf(b->url, sizeof(b->url), "%s", l->r.url[0] != '\0' ? l->r.url : l->url);
            b->secure   = l->r.secure;
            b->verified = l->r.verified;
            ksnprintf(b->trust, sizeof(b->trust), "%s", l->r.trust);
            b->zoom       = p->zoom > 0 ? p->zoom : 100;
            b->scroll     = 0;
            b->hover_link = -1;
            b->sel        = 0;
            b->drop       = NULL;
            b->caret = b->anchor = 0;
            if (b->want_scroll > 0) {
                b->scroll      = b->want_scroll;
                b->want_scroll = 0;
            }
            set_addr(b, b->url);
            if (front) {
                gui_set_title(w, p->doc.title[0] != '\0' ? p->doc.title : "Web");
                find_matches(w);
            }
            if (p->width != page_w(w)) {
                b->relayout = 1;
            }
            if (b->want_anchor[0] != '\0') {
                scroll_to_anchor(w, b->want_anchor);
                b->want_anchor[0] = '\0';
            }
            /* A field that asks for focus. */
            for (int i = 0; i < p->nitems; i++) {
                if (p->items[i].kind == IT_FIELD && node_attr(p->items[i].field, "autofocus") != NULL && text_kind(p->items[i].field)) {
                    if (front && !b->addr_focus) {
                        focus_field(w, p->items[i].field);
                    }
                    break;
                }
            }
            scroll_to(w, b->scroll);
        } else {
            /* A download, not a page: the page shown stays, and so does its place in history. */
            if (l->pushed && b->nback > 0 && strcmp(b->back[b->nback - 1].url, b->url) == 0) {
                b->nback--;
            }
            set_addr(b, b->url[0] != '\0' ? b->url : HOME);
        }
        gui_redraw(w);
    }
    adopt_images(w);
    if (l != NULL && l->adopted && l->phase == 3 && l->ngot == 0 && l->nfailed == 0) {
        /* All its pictures in: the loader is done with. */
        b->load = NULL;
        load_release(l);
        gui_redraw(w);
    }
    const uint64_t now = timer_now_ns() / 1000000;
    if (b->relayout && b->page != NULL && now - b->last_layout_ms > 300) {
        b->relayout       = 0;
        b->last_layout_ms = now;
        relayout(w, front);
    }
    if (b->load != NULL && (!b->load->done || b->load->phase < 3)) {
        gui_redraw(w); /* the line under the toolbar grows; a tab's dot turns */
    }
    if (b->notice[0] != '\0' && now >= b->notice_until && now < b->notice_until + 100) {
        gui_redraw(w);
    }
    /* Scripts: the window as they see it, and what they ask for. */
    web_script_scrolled(b->page, b->scroll, page_w(w), page_h(w));
    if (front) {
        script_requests(w);
    }
    web_script_unlock(held);
}

/* Each tab in turn as the one W() means: the code above is a tab's. */
static void w_tick(window_t *w)
{
    bw_t *bw = BW(w);
    if (bw == NULL) {
        return;
    }
    const int front = bw->cur;
    for (int i = 0; i < bw->n; i++) {
        bw->cur = i;
        tick_tab(w, i == front);
    }
    bw->cur = front;
    /* A download's progress at the foot. */
    download_t *d = web_download_get(0);
    if (d != NULL && (d->state == DL_RUNNING || timer_now_ns() / 1000000 < d->t1 + 5200)) {
        gui_redraw(w);
    }
}

static void w_resized(window_t *w)
{
    bw_t *bw = BW(w);
    for (int i = 0; bw != NULL && i < bw->n; i++) {
        if (bw->tab[i]->page != NULL && bw->tab[i]->page->width != page_w(w)) {
            bw->tab[i]->relayout = 1;
        }
    }
    gui_redraw(w);
}

static void w_open(window_t *w)
{
    bw_t *bw = kzalloc(sizeof(bw_t));
    w->priv  = bw;
    if (bw == NULL) {
        return;
    }
    bw->hover_tab = bw->hover_close = -1;
    bw->sugg_pick = bw->sugg_hover = -1;
    w->title_bg   = 0xE4E6EC;
    if (tab_open(w, HOME, 1) < 0) {
        kfree(bw);
        w->priv = NULL;
    }
}

static void w_close(window_t *w)
{
    bw_t *bw = BW(w);
    if (bw == NULL) {
        return;
    }
    if (menu_is_open()) {
        menu_close(); /* its pick would come to a window no longer here */
    }
    for (int i = 0; i < bw->n; i++) {
        tab_free(bw->tab[i]);
    }
    kfree(bw);
    w->priv = NULL;
}

const app_t app_web = {
    .name = "Web", .icon = ICON_WEB, .w = 1040, .h = 680, .min_w = 480, .min_h = 300, .flags = APP_SEAMLESS,
    .open = w_open, .draw = w_draw, .event = w_event, .tick = w_tick, .tick_ms = 50, .close = w_close,
    .resized = w_resized,
};
