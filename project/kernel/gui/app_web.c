/* Web: the browser.
 *
 * A page is fetched, parsed, styled and laid out by a task of its own (the
 * engine is kernel/web/), and handed to the window whole; the desktop's
 * task only draws it, the items in view. The same task then fetches the
 * page's pictures - PNG and JPEG - one by one, and the window lays the page
 * out again as they arrive, at most a few times a second.
 *
 * It depends on no one's service. The start page is its own; searches go to
 * DuckDuckGo's plain-HTML edition (lite.duckduckgo.com), which needs no
 * script and keeps no history, or wherever an address is typed. Pages'
 * scripts run on nyrf's own JavaScript engine, each page's on a task of
 * its own (kernel/web/script.c and dom.c; the hooks here are marked
 * "Scripts:"), and F12 shows what they wrote to the console. There is no
 * cookie store, nothing written about where it has been.
 *
 * The address bar tells how a page came: a green lock when TLS (1.3 or 1.2) and its
 * certificate checked out, an orange one - and a line under the toolbar
 * saying why - when the certificate did not, none for plain HTTP.
 *
 * Up to eight pages as tabs, each with its history and its own load going
 * on whether it is in front or not: Ctrl+T, Ctrl+W, Ctrl+Tab, and a link
 * opened with Ctrl or the middle button goes to a new one behind. Ctrl+F
 * finds in the page - every match marked, the one picked scrolled to. The
 * star in the address bar, or Ctrl+D, keeps a page in ~/.config/bookmarks,
 * and the start page shows them. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/input.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/png.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/web.h>

#define TABS_H     36
#define BAR_H      52
#define FIND_H     40
#define STATUS_H   24
#define TABS_MAX   8
#define MATCH_MAX  512
#define BOOKMARKS  NYSH_HOME "/.config/bookmarks"
#define HIST_MAX   32
#define IMAGES_MAX 48
#define HOME       "about:home"
#define SEARCH     "https://lite.duckduckgo.com/lite/?q="

surface_t *jpeg_decode(const uint8_t *data, size_t len, const char **why);

/* -- loading, on its own task -------------------------------------------------------------- */

typedef struct {
    node_t     *node;
    char        url[URL_MAX];
} want_t;

typedef struct {
    char         url[URL_MAX];
    char        *form;
    int          method;
    int          width;
    volatile int done, orphan;
    volatile int phase; /* 0 connecting, 1 styling, 2 pictures */
    page_t      *page;
    http_response_t r;
    /* Pictures: what to fetch, and what has come (taken by the window). */
    want_t      want[IMAGES_MAX];
    int         nwant;
    struct {
        node_t    *node;
        surface_t *s;
    } got[IMAGES_MAX];
    volatile int ngot, nfailed;
    node_t      *failed[IMAGES_MAX];
} load_t;

static const char start_page[] =
    "<!doctype html><html><head><title>New Tab</title><style>"
    "body{background:#f3f4f8;margin:0;color:#1d2027}"
    ".wrap{max-width:660px;margin:0 auto;padding:86px 24px 40px;text-align:center}"
    "h1{font-size:44px;font-weight:700;margin:0 0 10px;color:#22252e}"
    ".sub{color:#6c7180;margin:0 0 30px;font-size:16px}"
    "form{margin:0 0 40px}"
    ".tiles{margin:0 0 28px}"
    ".tiles a{display:inline-block;background:#ffffff;border:1px solid #dfe2ea;border-radius:12px;"
    "padding:14px 20px;margin:6px;color:#22252e;text-decoration:none;font-weight:600}"
    ".foot{color:#9aa0ad;font-size:13px}"
    "</style></head><body><div class=wrap>"
    "<h1>Where to?</h1>"
    "<p class=sub>Search the web, or type an address in the bar above.</p>"
    "<form action=\"https://lite.duckduckgo.com/lite/\" method=get>"
    "<input name=q size=44 placeholder=\"Search with DuckDuckGo\"> <input type=submit value=Search></form>"
    "%s"
    "<div class=tiles>"
    "<a href=\"https://en.wikipedia.org/wiki/Main_Page\">Wikipedia</a>"
    "<a href=\"https://news.ycombinator.com/\">Hacker News</a>"
    "<a href=\"https://lobste.rs/\">Lobsters</a>"
    "<a href=\"https://text.npr.org/\">NPR Text</a>"
    "<a href=\"https://lite.cnn.com/\">CNN Lite</a>"
    "<a href=\"https://www.debian.org/\">Debian</a>"
    "<a href=\"https://www.kernel.org/\">kernel.org</a>"
    "<a href=\"https://example.com/\">Example</a>"
    "</div>"
    "<p class=foot>nyrf Web &middot; scripts on its own engine (F12: their console) &middot; no history kept &middot; TLS 1.3 and 1.2, certificates checked</p>"
    "</div></body></html>";

static void escape_into(char *out, size_t cap, const char *s);

/* The start page, with the bookmarks first if there are any. */
static char *home_page(size_t *len)
{
    char    *data = NULL;
    uint64_t dl   = 0;
    char    *marks = kmalloc(16384);
    if (marks == NULL) {
        return NULL;
    }
    size_t m = 0;
    marks[0] = '\0';
    if (vfs_read_file(BOOKMARKS, NULL, &data, &dl) == VFS_OK && dl > 0) {
        m += (size_t)ksnprintf(marks, 16384, "<p class=sub style=\"margin:0 0 10px;font-weight:600\">Bookmarks</p><div class=tiles>");
        for (char *line = data; line < data + dl && m + 1400 < 16384;) {
            char *end = line;
            while (end < data + dl && *end != '\n') {
                end++;
            }
            *end      = '\0';
            char *tab = strchr(line, '\t');
            if (tab != NULL) {
                *tab = '\0';
                char u[600], t[300];
                escape_into(u, sizeof(u), line);
                escape_into(t, sizeof(t), tab[1] != '\0' ? tab + 1 : line);
                m += (size_t)ksnprintf(marks + m, 16384 - m, "<a href=\"%s\">%.60s</a>", u, t);
            }
            line = end + 1;
        }
        m += (size_t)ksnprintf(marks + m, 16384 - m, "</div>");
    }
    kfree(data);
    const size_t n = sizeof(start_page) + m + 16;
    char        *h = kmalloc(n);
    if (h != NULL) {
        *len = (size_t)ksnprintf(h, n, start_page, marks);
    }
    kfree(marks);
    return h;
}

static void escape_into(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; *s != '\0' && o + 6 < cap; s++) {
        if (*s == '<') {
            memcpy(out + o, "&lt;", 4), o += 4;
        } else if (*s == '&') {
            memcpy(out + o, "&amp;", 5), o += 5;
        } else {
            out[o++] = *s;
        }
    }
    out[o] = '\0';
}

/* A page of our own: errors, pictures, plain text, downloads. */
static char *made_page(const char *title, const char *body_html)
{
    const size_t n = strlen(body_html) + strlen(title) + 512;
    char        *h = kmalloc(n);
    if (h != NULL) {
        ksnprintf(h, n,
                  "<html><head><title>%s</title></head><body style=\"background:#f3f4f8;margin:0\">"
                  "<div style=\"max-width:640px;margin:0 auto;padding:90px 24px\">%s</div></body></html>",
                  title, body_html);
    }
    return h;
}

static void add_sheet(css_t *css, load_t *l, const char *href, const char *base)
{
    char url[URL_MAX];
    if (!url_resolve(base, href, url, sizeof(url))) {
        return;
    }
    http_response_t r;
    if (http_request(HTTP_GET, url, NULL, &r, 2u << 20, 8000) == 0 && r.status == 200 && r.body != NULL) {
        css_add(css, (const char *)r.body, r.len);
    }
    http_free(&r);
    (void)l;
}

/* Style sheets, in the order the page has them. */
static void sheets(css_t *css, load_t *l, node_t *n, const char *base, int *count)
{
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type != NODE_ELEMENT || l->orphan) {
            continue;
        }
        if (c->tag == TAG_STYLE && c->first != NULL && c->first->text != NULL) {
            const char *media = node_attr(c, "media");
            if (media == NULL || strstr(media, "print") == NULL) {
                css_add(css, c->first->text, strlen(c->first->text));
            }
        } else if (c->tag == TAG_LINK && *count < 10) {
            const char *rel = node_attr(c, "rel"), *href = node_attr(c, "href"), *media = node_attr(c, "media");
            if (rel != NULL && strstr(rel, "stylesheet") != NULL && strstr(rel, "alternate") == NULL && href != NULL &&
                (media == NULL || strstr(media, "print") == NULL)) {
                (*count)++;
                add_sheet(css, l, href, base);
            }
        } else {
            sheets(css, l, c, base, count);
        }
    }
}

static void collect_images(load_t *l, node_t *n, const char *base)
{
    for (node_t *c = n->first; c != NULL && l->nwant < IMAGES_MAX; c = c->next) {
        if (c->type != NODE_ELEMENT || (c->style != NULL && c->style->display == D_NONE)) {
            continue;
        }
        if (c->tag == TAG_IMG) {
            const char *src = node_attr(c, "src");
            const char *lazy = node_attr(c, "data-src");
            if ((src == NULL || strncmp(src, "data:", 5) == 0) && lazy != NULL) {
                src = lazy;
            }
            if (src != NULL && url_resolve(base, src, l->want[l->nwant].url, URL_MAX)) {
                l->want[l->nwant++].node = c;
            }
        }
        collect_images(l, c, base);
    }
}

static void free_page(page_t *p);

static int is_type(const char *t, const char *want)
{
    return strncmp(t, want, strlen(want)) == 0;
}

static void fetch_main(void *arg)
{
    load_t *l = arg;
    char   *html = NULL;
    size_t  hlen = 0;
    char    msg[1400];
    if (strcmp(l->url, HOME) == 0) {
        html = home_page(&hlen);
        ksnprintf(l->r.url, sizeof(l->r.url), "%s", HOME);
        l->r.status = 200;
    } else if (http_request(l->method, l->url, l->form, &l->r, 8u << 20, 30000) != 0) {
        char e[300], u[URL_MAX + 64];
        escape_into(e, sizeof(e), l->r.error);
        escape_into(u, sizeof(u), l->url);
        ksnprintf(msg, sizeof(msg),
                  "<h1 style=\"font-size:30px\">This page could not be opened</h1>"
                  "<p style=\"color:#6c7180\">%s</p><p style=\"color:#9aa0ad\">%s</p>", e, u);
        html = made_page("Could not open the page", msg);
        hlen = html != NULL ? strlen(html) : 0;
    } else {
        const char *t = l->r.type;
        if (t[0] == '\0' || is_type(t, "text/html") || is_type(t, "application/xhtml")) {
            html     = (char *)l->r.body;
            hlen     = l->r.len;
            l->r.body = NULL;
        } else if (is_type(t, "image/")) {
            char u[URL_MAX + 64];
            escape_into(u, sizeof(u), l->r.url);
            ksnprintf(msg, sizeof(msg), "<html><head><title>%s</title></head><body style=\"background:#1b1c21;margin:0\">"
                                        "<center><img src=\"%s\"></center></body></html>", u, u);
            html = kmalloc(strlen(msg) + 1);
            if (html != NULL) {
                memcpy(html, msg, strlen(msg) + 1);
                hlen = strlen(html);
            }
        } else if (is_type(t, "text/")) {
            /* Plain text, as it is. */
            const size_t n = l->r.len * 5 + 128;
            html           = kmalloc(n);
            if (html != NULL) {
                size_t o = (size_t)ksnprintf(html, n, "<html><body><pre style=\"white-space:pre-wrap\">");
                for (size_t i = 0; i < l->r.len && o + 8 < n; i++) {
                    const char c = (char)l->r.body[i];
                    if (c == '<') {
                        memcpy(html + o, "&lt;", 4), o += 4;
                    } else if (c == '&') {
                        memcpy(html + o, "&amp;", 5), o += 5;
                    } else {
                        html[o++] = c;
                    }
                }
                o += (size_t)ksnprintf(html + o, n - o, "</pre></body></html>");
                hlen = o;
            }
        } else {
            /* Anything else is a download: into ~/Downloads, by the address's last part. */
            const char *slash = strrchr(l->r.url, '/');
            char        name[96], path[VFS_PATH_MAX];
            ksnprintf(name, sizeof(name), "%s", slash != NULL && slash[1] != '\0' ? slash + 1 : "download");
            for (char *c = name; *c != '\0'; c++) {
                if (*c == '?' || *c == '#') {
                    *c = '\0';
                    break;
                }
            }
            vfs_mkdir_p(NYSH_HOME "/Downloads", NULL);
            ksnprintf(path, sizeof(path), "%s/Downloads/%s", NYSH_HOME, name);
            const int ok = vfs_write_file(path, NULL, l->r.body, l->r.len, 0) == VFS_OK;
            char      e[200];
            escape_into(e, sizeof(e), name);
            ksnprintf(msg, sizeof(msg),
                      "<h1 style=\"font-size:30px\">%s</h1><p style=\"color:#6c7180\">%s %u KiB of %s%s</p>",
                      ok ? "Downloaded" : "Not downloaded", ok ? "Saved" : "Could not save", (unsigned)(l->r.len / 1024),
                      l->r.type, ok ? " in ~/Downloads." : ".");
            (void)e;
            html = made_page(name, msg);
            hlen = html != NULL ? strlen(html) : 0;
        }
        http_free(&l->r);
    }

    /* Parsed, styled, laid out. */
    page_t *p = kzalloc(sizeof(page_t));
    if (p != NULL && html != NULL) {
        p->doc.arena = &p->arena;
        ksnprintf(p->doc.base, sizeof(p->doc.base), "%s", l->r.url);
        html_parse(&p->doc, html, hlen);
        if (strcmp(p->doc.base, l->r.url) != 0) {
            char b[URL_MAX];
            if (url_resolve(l->r.url, p->doc.base, b, sizeof(b))) {
                ksnprintf(p->doc.base, sizeof(p->doc.base), "%s", b);
            }
        }
        l->phase  = 1;
        css_t *c  = css_new(&p->arena, l->width);
        int    nsheets = 0;
        if (c != NULL && p->doc.root != NULL) {
            sheets(c, l, p->doc.root, p->doc.base, &nsheets);
        }
        css_apply(c, &p->doc);
        /* Scripts: the page's own run here, before its first layout (at this width, for what they
         * measure); the page is shared from then on. */
        p->width            = l->width;
        const int scripted = web_script_begin(p, c, l->r.url[0] != '\0' ? l->r.url : l->url);
        layout_page(p, l->width);
        collect_images(l, p->doc.root, p->doc.base);
        if (scripted) {
            web_script_end(p);
        }
    }
    kfree(html);
    sched_preempt_disable();
    l->page   = p;
    l->phase  = 2;
    l->done   = 1;
    sched_preempt_enable();

    /* The pictures, one at a time, until all are in or the window has gone. */
    for (int i = 0; i < l->nwant && !l->orphan; i++) {
        http_response_t r;
        surface_t      *s = NULL;
        if (http_request(HTTP_GET, l->want[i].url, NULL, &r, 6u << 20, 12000) == 0 && r.status == 200 && r.body != NULL) {
            const char *why = NULL;
            if (r.len > 8 && r.body[0] == 0x89 && r.body[1] == 'P') {
                s = png_decode(r.body, r.len, &why);
            } else if (r.len > 3 && r.body[0] == 0xFF && r.body[1] == 0xD8) {
                s = jpeg_decode(r.body, r.len, &why);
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
            l->got[l->ngot].node = l->want[i].node;
            l->got[l->ngot].s    = s;
            l->ngot++;
        } else if (s == NULL && l->nfailed < IMAGES_MAX) {
            l->failed[l->nfailed++] = l->want[i].node;
        }
        sched_preempt_enable();
    }

    sched_preempt_disable();
    const int orphan = l->orphan;
    l->phase         = 3;
    if (!orphan && l->page != NULL) {
        web_script_loaded(l->page); /* Scripts: the window's load event */
    }
    sched_preempt_enable();
    if (orphan) {
        for (int i = 0; i < l->ngot; i++) {
            surface_free(l->got[i].s);
        }
        /* A page let go of before it was done: nobody else will free it (or stop its scripts). */
        free_page(l->page);
        kfree(l->form);
        kfree(l);
    }
    sched_exit();
}

/* -- the window ------------------------------------------------------------------------------------ */

typedef struct {
    char url[URL_MAX];
    int  scroll;
} hist_t;

typedef struct {
    page_t  *page;
    char     url[URL_MAX];
    int      secure, verified;
    char     trust[96];
    int      scroll, want_scroll;
    hist_t   back[HIST_MAX], fwd[HIST_MAX];
    int      nback, nfwd;
    load_t  *load;
    uint64_t load_t0;
    int      relayout;          /* pictures came: lay out again */
    uint64_t last_layout_ms;
    char     addr[URL_MAX];
    int      addr_len, addr_focus, addr_all;
    int      hover_link, hover_btn;
    int      pressed_link;
    int      dragging_bar, drag_y0, drag_scroll0;
} web_t;

/* The window: its tabs, and the find bar. */
typedef struct {
    web_t *tab[TABS_MAX];
    int    n, cur;
    int    hover_tab, hover_close, hover_plus, hover_star;
    int    find, find_typing;
    int    console;            /* Scripts: F12, the page's console */
    char   q[64];
    int    qn;
    int    match, nmatch;
    struct {
        int item, off;
    } m[MATCH_MAX];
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

static int page_h(const window_t *w)
{
    const web_t *b = W(w);
    return w->content->h - chrome_h(w) - (b->secure && !b->verified && b->page != NULL ? STATUS_H : 0);
}

static int page_top(const window_t *w)
{
    const web_t *b = W(w);
    return chrome_h(w) + (b->secure && !b->verified && b->page != NULL ? STATUS_H : 0);
}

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
    }
    kfree(p->items);
    kfree(p->links);
    kfree(p->images);
    arena_free(&p->arena);
    kfree(p);
}

static void drop_load(web_t *b)
{
    if (b->load == NULL) {
        return;
    }
    sched_preempt_disable();
    load_t *l = b->load;
    if (l->phase == 3) {
        sched_preempt_enable();
        for (int i = 0; i < l->ngot; i++) {
            surface_free(l->got[i].s);
        }
        if (l->done && l->page != b->page) {
            free_page(l->page);
        }
        kfree(l->form);
        kfree(l);
    } else {
        l->orphan = 1;
        if (l->done && l->page != b->page) {
            page_t *p = l->page;
            l->page   = NULL;
            sched_preempt_enable();
            free_page(p);
        } else {
            if (l->done) {
                l->page = NULL; /* the tab's now: the loader must not free it */
            }
            sched_preempt_enable();
        }
    }
    b->load = NULL;
}

static void set_addr(web_t *b, const char *s)
{
    ksnprintf(b->addr, sizeof(b->addr), "%s", strcmp(s, HOME) == 0 ? "" : s);
    b->addr_len = (int)strlen(b->addr);
}

static void navigate(window_t *w, const char *url, int method, const char *form, int remember)
{
    web_t *b = W(w);
    drop_load(b);
    if (remember && b->url[0] != '\0') {
        if (b->nback == HIST_MAX) {
            memmove(b->back, b->back + 1, sizeof(hist_t) * (HIST_MAX - 1));
            b->nback--;
        }
        ksnprintf(b->back[b->nback].url, URL_MAX, "%s", b->url);
        b->back[b->nback++].scroll = b->scroll;
        b->nfwd                    = 0;
    }
    load_t *l = kzalloc(sizeof(load_t));
    if (l == NULL) {
        return;
    }
    ksnprintf(l->url, sizeof(l->url), "%s", url);
    l->method = method;
    if (form != NULL) {
        l->form = kmalloc(strlen(form) + 1);
        if (l->form != NULL) {
            memcpy(l->form, form, strlen(form) + 1);
        }
    }
    l->width = page_w(w);
    if (sched_create("web", fetch_main, l, SCHED_PRIO_SHELL) < 0) {
        kfree(l->form);
        kfree(l);
        return;
    }
    b->load       = l;
    b->load_t0    = timer_now_ns();
    b->addr_focus = 0;
    set_addr(b, url);
    gui_redraw(w);
}

/* What was typed: an address, or words to search for. */
static void go_typed(window_t *w, const char *typed)
{
    while (*typed == ' ') {
        typed++;
    }
    if (*typed == '\0') {
        navigate(w, HOME, HTTP_GET, NULL, 1);
        return;
    }
    char url[URL_MAX];
    int  has_space = strchr(typed, ' ') != NULL, has_dot = strchr(typed, '.') != NULL;
    if (strstr(typed, "://") != NULL || strncmp(typed, "about:", 6) == 0) {
        ksnprintf(url, sizeof(url), "%s", typed);
    } else if (!has_space && (has_dot || strncmp(typed, "localhost", 9) == 0)) {
        ksnprintf(url, sizeof(url), "https://%s", typed);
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
    navigate(w, url, HTTP_GET, NULL, 1);
}

static web_t *tab_make(void)
{
    web_t *b = kzalloc(sizeof(web_t));
    if (b != NULL) {
        b->hover_link   = -1;
        b->pressed_link = -1;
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
    find_matches(w);
    gui_redraw(w);
}

/* A new tab after the one in front, at url: in front itself, or behind. */
static int tab_open(window_t *w, const char *url, int front)
{
    bw_t *bw = BW(w);
    if (bw->n == TABS_MAX) {
        gui_notify("Web", "Eight tabs are open: close one to open another.");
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
    navigate(w, url, HTTP_GET, NULL, 0);
    if (!front && bw->n > 1) {
        bw->cur = was;
    }
    tab_shown(w);
    return at;
}

static void tab_close(window_t *w, int i)
{
    bw_t *bw = BW(w);
    if (bw->n == 1) {
        navigate(w, HOME, HTTP_GET, NULL, 1); /* the last: the start page, not an empty window */
        return;
    }
    tab_free(bw->tab[i]);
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
    if (b->url[0] == '\0' || strcmp(b->url, HOME) == 0) {
        navigate(w, url, HTTP_GET, NULL, 1);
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
    navigate(w, url, HTTP_GET, NULL, 0);
    b->want_scroll = scroll;
}

/* -- forms ----------------------------------------------------------------------------------------------- */

static int text_field(const node_t *n)
{
    if (n->tag == TAG_TEXTAREA) {
        return 1;
    }
    if (n->tag != TAG_INPUT) {
        return 0;
    }
    const char *t = node_attr(n, "type");
    return t == NULL || strcmp(t, "text") == 0 || strcmp(t, "search") == 0 || strcmp(t, "email") == 0 ||
           strcmp(t, "url") == 0 || strcmp(t, "password") == 0 || strcmp(t, "tel") == 0 || strcmp(t, "number") == 0;
}

static char *field_value(page_t *p, node_t *n)
{
    if (n->value == NULL) {
        n->value = arena_alloc(&p->arena, 512);
        if (n->value != NULL) {
            const char *v = node_attr(n, "value");
            if (n->tag == TAG_TEXTAREA && n->first != NULL && n->first->text != NULL) {
                v = n->first->text;
            }
            ksnprintf(n->value, 512, "%s", v != NULL ? v : "");
        }
    }
    return n->value;
}

static void urlencode(char *out, size_t cap, size_t *o, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    for (; *s != '\0' && *o + 4 < cap; s++) {
        const uint8_t c = (uint8_t)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[(*o)++] = (char)c;
        } else if (c == ' ') {
            out[(*o)++] = '+';
        } else {
            out[(*o)++] = '%', out[(*o)++] = hex[c >> 4], out[(*o)++] = hex[c & 15];
        }
    }
    out[*o] = '\0';
}

static void form_fields(page_t *p, node_t *n, node_t *pressed, char *out, size_t cap, size_t *o)
{
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type != NODE_ELEMENT) {
            continue;
        }
        const char *name = node_attr(c, "name");
        const char *val  = NULL;
        char        opt[256];
        if (name != NULL && c->tag == TAG_INPUT) {
            const char *t = node_attr(c, "type");
            if (text_field(c)) {
                val = field_value(p, c);
            } else if (t != NULL && strcmp(t, "hidden") == 0) {
                val = node_attr(c, "value");
            } else if (t != NULL && (strcmp(t, "checkbox") == 0 || strcmp(t, "radio") == 0)) {
                const int on = c->value != NULL ? c->checked : node_attr(c, "checked") != NULL;
                val          = on ? (node_attr(c, "value") != NULL ? node_attr(c, "value") : "on") : NULL;
            } else if (c == pressed) {
                val = node_attr(c, "value");
            }
        } else if (name != NULL && c->tag == TAG_TEXTAREA) {
            val = field_value(p, c);
        } else if (name != NULL && c->tag == TAG_BUTTON && c == pressed) {
            val = node_attr(c, "value");
        } else if (name != NULL && c->tag == TAG_SELECT) {
            /* The chosen option: the one marked selected, or the first. */
            node_t *chosen = NULL;
            for (node_t *op = c->first; op != NULL; op = op->next) {
                if (op->tag == TAG_OPTION && (chosen == NULL || node_attr(op, "selected") != NULL || op->checked)) {
                    chosen = op;
                }
            }
            if (chosen != NULL) {
                val = node_attr(chosen, "value");
                if (val == NULL && chosen->first != NULL && chosen->first->text != NULL) {
                    ksnprintf(opt, sizeof(opt), "%s", chosen->first->text);
                    val = opt;
                }
            }
        }
        if (name != NULL && val != NULL && *o + 4 < cap) {
            if (*o > 0) {
                out[(*o)++] = '&';
            }
            urlencode(out, cap, o, name);
            out[(*o)++] = '=';
            urlencode(out, cap, o, val);
        }
        if (c->tag != TAG_SELECT) {
            form_fields(p, c, pressed, out, cap, o);
        }
    }
}

static void submit(window_t *w, node_t *from)
{
    web_t  *b    = W(w);
    node_t *form = from;
    while (form != NULL && form->tag != TAG_FORM) {
        form = form->parent;
    }
    if (form == NULL || b->page == NULL) {
        return;
    }
    char  *query = kmalloc(4096);
    size_t o     = 0;
    if (query == NULL) {
        return;
    }
    query[0] = '\0';
    form_fields(b->page, form, from, query, 4096, &o);
    const char *action = node_attr(form, "action");
    const char *method = node_attr(form, "method");
    char        url[URL_MAX], target[URL_MAX];
    if (action == NULL || action[0] == '\0' || !url_resolve(b->page->doc.base, action, target, sizeof(target))) {
        ksnprintf(target, sizeof(target), "%s", b->url);
    }
    const int post = method != NULL && (method[0] == 'p' || method[0] == 'P');
    if (post) {
        navigate(w, target, HTTP_POST, query, 1);
    } else {
        char *q = strchr(target, '?');
        if (q != NULL) {
            *q = '\0';
        }
        ksnprintf(url, sizeof(url), "%s?%s", target, query);
        navigate(w, url, HTTP_GET, NULL, 1);
    }
    kfree(query);
}

/* -- drawing ------------------------------------------------------------------------------------------- */

static face_t *face_of(int font)
{
    return font == FONT_BOLD ? face_bold : font == FONT_LIGHT ? face_light : face_regular;
}

static uint32_t argb(uint32_t c)
{
    const uint32_t a = c >> 24;
    return a == 255 ? GFX_RGB(c & 0xFFFFFF) : gfx_rgba(c & 0xFFFFFF, a);
}

static void draw_item(canvas_t *c, const web_t *b, const page_t *p, const item_t *it, int dy)
{
    const int x = it->x, y = it->y - dy;
    switch (it->kind) {
    case IT_RECT:
        if (it->radius > 0 && it->w > 2 * it->radius && it->h > 2 * it->radius) {
            gfx_rrect(c, x, y, it->w, it->h, it->radius, argb(it->color));
        } else {
            gfx_fill(c, x, y, it->w, it->h, argb(it->color));
        }
        break;
    case IT_TEXT: {
        const int hover = it->link >= 0 && it->link == b->hover_link;
        const uint32_t col = GFX_RGB(hover ? 0x1748B0 : it->color);
        if (it->font == FONT_MONO) {
            ui_mono(c, x, y + it->base - 12, it->text, it->len, col);
        } else {
            char buf[512];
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
        const image_t *im = it->image >= 0 && it->image < p->nimages ? &p->images[it->image] : NULL;
        if (im != NULL && im->pixels != NULL) {
            gfx_blit_scaled(c, rect_make(x, y, it->w, it->h), im->pixels, rect_make(0, 0, im->pixels->w, im->pixels->h), 255);
        } else {
            gfx_rrect(c, x, y, it->w, it->h, 4, GFX_RGB(0xE7E9EF));
        }
        break;
    }
    case IT_BULLET:
        if (it->base == LS_SQUARE) {
            gfx_fill(c, x, y, it->w, it->h, GFX_RGB(it->color));
        } else if (it->base == LS_CIRCLE) {
            gfx_circle(c, FX(x) + FX(it->w) / 2, FX(y) + FX(it->h) / 2, FX(it->w) / 2, GFX_RGB(it->color));
            gfx_circle(c, FX(x) + FX(it->w) / 2, FX(y) + FX(it->h) / 2, FX(it->w) / 2 - FX(1), GFX_RGB(0xFFFFFF));
        } else {
            gfx_circle(c, FX(x) + FX(it->w) / 2, FX(y) + FX(it->h) / 2, FX(it->w) / 2, GFX_RGB(it->color));
        }
        break;
    case IT_FIELD: {
        node_t     *n    = it->field;
        const char *type = node_attr(n, "type");
        const int   focused = p->focus == n;
        if (n->tag == TAG_INPUT && type != NULL && (strcmp(type, "checkbox") == 0 || strcmp(type, "radio") == 0)) {
            const int on = n->value != NULL ? n->checked : node_attr(n, "checked") != NULL;
            const int r  = strcmp(type, "radio") == 0 ? 8 : 4;
            gfx_rrect(c, x, y, 16, 16, r, GFX_RGB(on ? ui_accent : 0xFFFFFF));
            gfx_rrect_stroke(c, x, y, 16, 16, r, GFX_RGB(on ? ui_accent : 0xA9AEBA));
            if (on) {
                ui_glyph(c, GLYPH_CHECK, x + 8, y + 8, 10, GFX_RGB(0xFFFFFF));
            }
            break;
        }
        const int button = n->tag == TAG_BUTTON ||
                           (n->tag == TAG_INPUT && type != NULL && (strcmp(type, "submit") == 0 || strcmp(type, "button") == 0 ||
                                                                    strcmp(type, "reset") == 0 || strcmp(type, "image") == 0));
        char label[256];
        label[0] = '\0';
        if (button) {
            gfx_rrect_gradient(c, x, y, it->w, it->h, 8, GFX_RGB(0xFFFFFF), GFX_RGB(0xEEF0F4));
            gfx_rrect_stroke(c, x, y, it->w, it->h, 8, GFX_RGB(0xC3C7D0));
            if (n->tag == TAG_BUTTON) {
                size_t o = 0;
                for (const node_t *t = n->first; t != NULL && o + 1 < sizeof(label); t = t->next) {
                    if (t->type == NODE_TEXT) {
                        for (const char *s = t->text; *s != '\0' && o + 1 < sizeof(label); s++) {
                            label[o++] = *s == '\n' || *s == '\t' ? ' ' : *s;
                        }
                    }
                }
                label[o] = '\0';
            } else {
                const char *v = node_attr(n, "value");
                ksnprintf(label, sizeof(label), "%s", v != NULL ? v : strcmp(type, "reset") == 0 ? "Reset" : "Submit");
            }
            const char *l = label;
            while (*l == ' ') {
                l++;
            }
            text_draw_centered(c, face_bold, it->size > 15 ? 14 : it->size, x + it->w / 2, y + it->h / 2 + 5,
                               GFX_RGB(0x22252E), l);
            break;
        }
        gfx_rrect(c, x, y, it->w, it->h, 8, GFX_RGB(0xFFFFFF));
        gfx_rrect_stroke(c, x, y, it->w, it->h, 8, GFX_RGB(focused ? ui_accent : 0xC3C7D0));
        if (focused) {
            gfx_rrect_stroke(c, x - 1, y - 1, it->w + 2, it->h + 2, 9, gfx_rgba(ui_accent, 90));
        }
        canvas_t inner = canvas_sub(c, x + 8, y, it->w - 16, it->h);
        if (n->tag == TAG_SELECT) {
            node_t *chosen = NULL;
            for (node_t *op = n->first; op != NULL; op = op->next) {
                if (op->tag == TAG_OPTION && (chosen == NULL || node_attr(op, "selected") != NULL || op->checked)) {
                    chosen = op;
                }
            }
            if (chosen != NULL && chosen->first != NULL && chosen->first->text != NULL) {
                ksnprintf(label, sizeof(label), "%s", chosen->first->text);
            }
            text_draw_ex(&inner, face_regular, 14, 0, it->h / 2 + 5, GFX_RGB(0x22252E), label, 0, it->w - 40);
            ui_glyph(c, GLYPH_CHEVRON, x + it->w - 14, y + it->h / 2, 10, GFX_RGB(0x6C7180));
            break;
        }
        const char *v = n->value;
        if (v == NULL) {
            v = node_attr(n, "value");
        }
        const int   pw          = type != NULL && strcmp(type, "password") == 0;
        const char *placeholder = node_attr(n, "placeholder");
        if (v != NULL && v[0] != '\0') {
            if (pw) {
                char dots[128];
                size_t k = strlen(v) < 40 ? strlen(v) : 40, o = 0;
                for (size_t i = 0; i < k; i++) {
                    memcpy(dots + o, "\xE2\x80\xA2", 3), o += 3;
                }
                dots[o] = '\0';
                text_draw(&inner, face_regular, 14, 0, it->h / 2 + 5, GFX_RGB(0x22252E), dots);
            } else {
                /* The end of it in view, where typing happens. */
                const int full = text_width(face_regular, 14, v);
                const int off  = focused && full > it->w - 20 ? full - (it->w - 20) : 0;
                text_draw(&inner, face_regular, 14, -off, it->h / 2 + 5, GFX_RGB(0x22252E), v);
                if (focused) {
                    gfx_fill(&inner, full - off + 1, 6, 2, it->h - 12, GFX_RGB(ui_accent));
                }
            }
        } else {
            if (placeholder != NULL) {
                text_draw_ex(&inner, face_regular, 14, 0, it->h / 2 + 5, GFX_RGB(0x9AA0AD), placeholder, 0, it->w - 20);
            }
            if (focused) {
                gfx_fill(&inner, 1, 6, 2, it->h - 12, GFX_RGB(ui_accent));
            }
        }
        break;
    }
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

static rect_t tab_rect(const window_t *w, int i)
{
    const bw_t *bw    = BW(w);
    const int   avail = w->content->w - 16 - 36;
    int         tw    = bw->n > 0 ? avail / bw->n - 4 : 220;
    tw                = tw > 230 ? 230 : tw < 80 ? 80 : tw;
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

/* -- bookmarks -------------------------------------------------------------------------------- */

static int bookmarked(const char *url)
{
    char    *data;
    uint64_t len;
    if (url[0] == '\0' || vfs_read_file(BOOKMARKS, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    const size_t ul = strlen(url);
    int          found = 0;
    for (char *line = data; line < data + len && !found;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        found = (size_t)(end - line) > ul && memcmp(line, url, ul) == 0 && line[ul] == '\t';
        line  = end + 1;
    }
    kfree(data);
    return found;
}

/* The page in front kept, or let go if it was. */
static void toggle_bookmark(window_t *w)
{
    web_t *b = W(w);
    if (b == NULL || b->url[0] == '\0' || strcmp(b->url, HOME) == 0) {
        return;
    }
    char    *data = NULL;
    uint64_t len  = 0;
    vfs_read_file(BOOKMARKS, NULL, &data, &len);
    const size_t ul   = strlen(b->url);
    char        *out  = kmalloc(len + URL_MAX + 200);
    size_t       o    = 0;
    int          had  = 0;
    if (out == NULL) {
        kfree(data);
        return;
    }
    for (char *line = data; data != NULL && line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        const size_t n = (size_t)(end - line);
        if (n > ul && memcmp(line, b->url, ul) == 0 && line[ul] == '\t') {
            had = 1;
        } else if (n > 0) {
            memcpy(out + o, line, n);
            o += n;
            out[o++] = '\n';
        }
        line = end + 1;
    }
    if (!had) {
        const char *title = b->page != NULL && b->page->doc.title[0] != '\0' ? b->page->doc.title : b->url;
        o += (size_t)ksnprintf(out + o, URL_MAX + 200, "%s\t%.150s\n", b->url, title);
    }
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(BOOKMARKS, NULL, out, o, 0);
    kfree(out);
    kfree(data);
    gui_notify(had ? "Bookmark removed" : "Bookmarked", had ? "It is no longer on the start page." : "It is on the start page now.");
}

/* -- finding in the page ---------------------------------------------------------------------- */

static int lower_c(int ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
}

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
    if (bw->nmatch == 0 || b->page == NULL) {
        return;
    }
    const item_t *it = &b->page->items[bw->m[bw->match].item];
    if (it->y < b->scroll + 20 || it->y + it->h > b->scroll + page_h(w) - 20) {
        scroll_to(w, it->y - page_h(w) / 3);
    }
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

static void w_draw(window_t *w, canvas_t *c)
{
    web_t    *b  = W(w);
    const int cw = w->content->w, ch = w->content->h;
    const int top = page_top(w), ph = page_h(w);
    page_t   *p  = b->page;
    struct script *held = web_script_lock(p); /* Scripts: the page holds still while it is drawn */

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
        /* The scroll bar. */
        if (p->height > ph) {
            const int track = ph - 8, thumb = track * ph / p->height < 30 ? 30 : track * ph / p->height;
            const int pos   = (track - thumb) * b->scroll / (p->height - ph);
            gfx_rrect(c, cw - 9, top + 4 + pos, 6, thumb, 3, gfx_rgba(0x30333C, b->dragging_bar ? 150 : 90));
        }
    }
    bw_t *bw = BW(w);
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
            int x0, mw;
            if (it->font == FONT_MONO) {
                x0 = it->x + bw->m[i].off * 8, mw = bw->qn * 8;
            } else {
                x0 = it->x + text_width_n(face_of(it->font), it->size, it->text, bw->m[i].off, 0);
                mw = text_width_n(face_of(it->font), it->size, it->text + bw->m[i].off, bw->qn, 0);
            }
            gfx_rrect(&pc, x0 - 1, it->y - b->scroll, mw + 2, it->h, 3,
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
        while (p != NULL && web_script_console(p, n, line, sizeof(line), &level)) {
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
    if (b->secure && !b->verified && p != NULL) {
        gfx_fill(c, 0, ch0, cw, STATUS_H, GFX_RGB(0xFFF1D6));
        char line[160];
        ksnprintf(line, sizeof(line), "Not verified: %s. Anyone on the way could read or change this page.", b->trust);
        text_draw_ex(c, face_regular, 12, 14, ch0 + 16, GFX_RGB(0x8A5A00), line, 0, cw - 28);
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
                            : t->load != NULL                                ? "Loading\xE2\x80\xA6"
                                                                             : "New Tab";
        const int loading = t->load != NULL && !t->load->done;
        if (loading) {
            gfx_circle(c, FX(r.x + 14), FX(r.y + r.h / 2), FX(4), GFX_RGB(ui_accent));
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
        const int qw = bw->qn > 0 ? text_draw_ex(c, face_regular, 13, f.x + 10, f.y + f.h / 2 + 5, GFX_RGB(0x1D2027), bw->q, 0, f.w - 20)
                                  : (text_draw(c, face_regular, 13, f.x + 10, f.y + f.h / 2 + 5, GFX_RGB(0x9AA0AD), "Find in the page"), 0);
        if (bw->find_typing) {
            gfx_fill(c, f.x + 10 + qw + 1, f.y + 6, 2, f.h - 12, GFX_RGB(ui_accent));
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
    if (!b->addr_focus && b->url[0] != '\0' && strncmp(b->url, "about:", 6) != 0) {
        if (b->secure) {
            lock_glyph(c, tx, a.y + 9, GFX_RGB(b->verified ? 0x23A55A : 0xE38A00));
            tx += 20;
        }
    }
    /* The star: this page kept, or not yet. */
    if (!b->addr_focus && b->url[0] != '\0' && strcmp(b->url, HOME) != 0) {
        const rect_t sr = star_rect(w);
        const int    on = bookmarked(b->url);
        if (bw->hover_star) {
            gfx_rrect(c, sr.x, sr.y, sr.w, sr.h, 8, GFX_RGB(0xEEF0F4));
        }
        text_draw_centered(c, face_regular, 17, sr.x + sr.w / 2, sr.y + sr.h / 2 + 6, GFX_RGB(on ? 0xF5A623 : 0x9AA0AD),
                           on ? "\xE2\x98\x85" : "\xE2\x98\x86");
    }
    canvas_t ac = canvas_sub(c, tx, a.y, a.x + a.w - tx - 50, a.h);
    if (b->addr_focus) {
        if (b->addr_all && b->addr_len > 0) {
            const int sw = text_width(face_regular, 14, b->addr);
            gfx_rrect(&ac, -2, 8, sw + 4, a.h - 16, 4, gfx_rgba(ui_accent, 70));
        }
        const int full = text_width(face_regular, 14, b->addr);
        const int off  = full > ac.clip.w - 10 ? full - (ac.clip.w - 10) : 0;
        text_draw(&ac, face_regular, 14, -off, a.h / 2 + 5, GFX_RGB(0x1D2027), b->addr);
        if (!b->addr_all) {
            gfx_fill(&ac, full - off + 1, 9, 2, a.h - 18, GFX_RGB(ui_accent));
        }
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
        char h[160];
        const size_t hl = (size_t)(rest - host) < sizeof(h) - 1 ? (size_t)(rest - host) : sizeof(h) - 1;
        memcpy(h, host, hl);
        h[hl]       = '\0';
        const int w1 = text_draw(&ac, face_regular, 14, 0, a.h / 2 + 5, GFX_RGB(0x1D2027), h);
        if (strcmp(rest, "/") != 0) {
            text_draw_ex(&ac, face_regular, 14, w1, a.h / 2 + 5, GFX_RGB(0x9AA0AD), rest, 0, ac.clip.w - w1);
        }
    }
    /* Loading: a line growing under the toolbar. */
    if (b->load != NULL && !b->load->done) {
        const uint64_t ms   = (timer_now_ns() - b->load_t0) / 1000000;
        const int      span = (int)((uint64_t)cw * (ms < 9000 ? ms + 300 : 9300) / 10000);
        gfx_fill(c, 0, TABS_H + BAR_H - 2, span, 2, GFX_RGB(ui_accent));
    }
    /* Where a link goes, at the foot of the page. */
    if (p != NULL && b->hover_link >= 0 && b->hover_link < p->nlinks) {
        char url[URL_MAX];
        if (url_resolve(p->doc.base, p->links[b->hover_link].href, url, sizeof(url))) {
            const int tw = text_width(face_regular, 12, url) + 20;
            const int ww = tw < cw / 2 ? tw : cw / 2;
            gfx_rrect(c, 8, ch - 30, ww, 22, 8, gfx_rgba(0x1D2027, 225));
            canvas_t sc = canvas_sub(c, 18, ch - 30, ww - 20, 22);
            text_draw_ex(&sc, face_regular, 12, 0, 15, GFX_RGB(0xFFFFFF), url, 0, ww - 20);
        }
    }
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

static void follow(window_t *w, int link)
{
    web_t *b = W(w);
    if (b->page == NULL || link < 0 || link >= b->page->nlinks) {
        return;
    }
    const char *href = b->page->links[link].href;
    if (href[0] == '#') {
        return; /* a place in this page: not followed (yet) */
    }
    char url[URL_MAX];
    if (url_resolve(b->page->doc.base, href, url, sizeof(url))) {
        navigate(w, url, HTTP_GET, NULL, 1);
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

static void press(window_t *w, int k)
{
    web_t *b = W(w);
    switch (k) {
    case B_BACK: history_go(w, 0); break;
    case B_FWD: history_go(w, 1); break;
    case B_RELOAD:
        if (b->load != NULL && !b->load->done) {
            drop_load(b);
        } else if (b->url[0] != '\0') {
            const int s = b->scroll;
            char      url[URL_MAX];
            ksnprintf(url, sizeof(url), "%s", b->url);
            navigate(w, url, HTTP_GET, NULL, 0);
            b->want_scroll = s;
        }
        break;
    case B_HOME: navigate(w, HOME, HTTP_GET, NULL, 1); break;
    case B_ADDR:
        b->addr_focus = 1;
        b->addr_all   = 1;
        set_addr(b, b->url);
        if (b->page != NULL) {
            b->page->focus = NULL;
        }
        break;
    default: break;
    }
    gui_redraw(w);
}

static void type_into(char *buf, size_t cap, int *len, const gui_event_t *e)
{
    if (e->key == '\b') {
        while (*len > 0 && ((uint8_t)buf[*len - 1] & 0xC0) == 0x80) {
            (*len)--;
        }
        if (*len > 0) {
            (*len)--;
        }
    } else if (e->key >= 32 && e->key < 0x100 && *len + 2 < (int)cap) {
        if (e->key < 0x80) {
            buf[(*len)++] = (char)e->key;
        } else {
            buf[(*len)++] = (char)(0xC0 | (e->key >> 6));
            buf[(*len)++] = (char)(0x80 | (e->key & 0x3F));
        }
    }
    buf[*len] = '\0';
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
    bw_t *bw        = BW(w);
    bw->find        = 1;
    bw->find_typing = 1;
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

static void w_event(window_t *w, const gui_event_t *e)
{
    bw_t     *bw  = BW(w);
    web_t    *b   = W(w);
    page_t   *p   = b->page;
    const int top = page_top(w);
    struct script *held = web_script_lock(p); /* Scripts: the page holds still while input changes it */
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        chrome_hover(w, e->x, e->y);
        if (e->y < TABS_H) {
            if (bw->hover_close >= 0) {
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
            const int k = btn_at(w, e->x, e->y);
            press(w, k);
            if (k != B_ADDR) {
                b->addr_focus = 0;
            } else {
                bw->find_typing = 0;
            }
            break;
        }
        b->addr_focus   = 0;
        bw->find_typing = 0;
        if (p != NULL && p->height > page_h(w) && e->x >= w->content->w - 12) {
            b->dragging_bar = 1;
            b->drag_y0      = e->y;
            b->drag_scroll0 = b->scroll;
            break;
        }
        if (p == NULL) {
            break;
        }
        node_t   *f    = NULL;
        const int link = layout_hit(p, e->x, e->y - top + b->scroll, &f);
        /* Scripts: the page's handlers hear of the press, and say whether its link or submit goes ahead. */
        const int scripted = web_script_click(p, e->x, e->y - top + b->scroll, f, link,
                                              input_modifiers() | ((e->button & MOUSE_MIDDLE) ? MOD_CTRL : 0));
        p->focus       = NULL;
        if (f != NULL) {
            const char *type = node_attr(f, "type");
            if (text_field(f)) {
                p->focus = f;
                field_value(p, f);
            } else if (f->tag == TAG_INPUT && type != NULL && (strcmp(type, "checkbox") == 0 || strcmp(type, "radio") == 0)) {
                if (f->value == NULL) {
                    f->checked = node_attr(f, "checked") != NULL;
                    field_value(p, f);
                }
                f->checked = strcmp(type, "radio") == 0 ? 1 : !f->checked;
            } else if (f->tag == TAG_SELECT) {
                /* The next option, round and round. */
                node_t *first = NULL, *cur = NULL, *next = NULL;
                for (node_t *op = f->first; op != NULL; op = op->next) {
                    if (op->tag != TAG_OPTION) {
                        continue;
                    }
                    first = first == NULL ? op : first;
                    if (cur != NULL && next == NULL) {
                        next = op;
                    }
                    if (node_attr(op, "selected") != NULL || op->checked) {
                        cur = op;
                    }
                }
                cur  = cur != NULL ? cur : first;
                next = next != NULL ? next : first;
                for (node_t *op = f->first; op != NULL; op = op->next) {
                    op->checked = op == next;
                    for (attr_t *a = op->attrs; a != NULL; a = a->next) {
                        if (strcmp(a->name, "selected") == 0) {
                            a->name = "was-selected";
                        }
                    }
                }
            } else {
                const char *t = node_attr(f, "type");
                if (f->tag == TAG_BUTTON ? (t == NULL || strcmp(t, "submit") == 0) : (t != NULL && (strcmp(t, "submit") == 0 || strcmp(t, "image") == 0))) {
                    if (!scripted) {
                        submit(w, f);
                    }
                    break;
                }
            }
            gui_redraw(w);
            break;
        }
        b->pressed_link = scripted ? -1 : link;
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_UP:
        b->dragging_bar = 0;
        if (p != NULL && e->y >= top && b->pressed_link >= 0) {
            node_t   *f;
            const int link = layout_hit(p, e->x, e->y - top + b->scroll, &f);
            if (link == b->pressed_link) {
                /* With Ctrl or the middle button: a tab of its own, behind. */
                if ((e->button & MOUSE_MIDDLE) || (input_modifiers() & MOD_CTRL)) {
                    char url[URL_MAX];
                    const char *href = p->links[link].href;
                    if (href[0] != '#' && url_resolve(p->doc.base, href, url, sizeof(url))) {
                        tab_open(w, url, 0);
                    }
                } else {
                    follow(w, link);
                }
            }
        }
        b->pressed_link = -1;
        break;
    case GUI_MOUSE_MOVE: {
        if (b->dragging_bar && p != NULL) {
            const int track = page_h(w) - 8;
            scroll_to(w, b->drag_scroll0 + (e->y - b->drag_y0) * p->height / (track > 0 ? track : 1));
            break;
        }
        int link = -1;
        if (p != NULL && e->y >= top) {
            node_t *f;
            link = layout_hit(p, e->x, e->y - top + b->scroll, &f);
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
    case GUI_WHEEL: scroll_to(w, b->scroll + e->wheel * 60); break;
    case GUI_KEY: {
        const uint16_t k    = e->key;
        const int      ctrl = (e->mods & MOD_CTRL) != 0;
        /* Ctrl and a letter comes as the letter's control code. */
        if (k == 0x14 || (ctrl && (k == 't' || k == 'T'))) {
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
            if (k == 0x1B) {
                bw->find = 0, bw->find_typing = 0;
            } else if (k == '\n') {
                find_step(w, (e->mods & MOD_SHIFT) != 0);
            } else if (k == '\b' || (k >= 32 && k < 0x7F)) {
                if (k == '\b') {
                    bw->qn = bw->qn > 0 ? bw->qn - 1 : 0;
                } else if (bw->qn + 1 < (int)sizeof(bw->q)) {
                    bw->q[bw->qn++] = (char)k;
                }
                bw->q[bw->qn] = '\0';
                bw->match     = 0;
                find_matches(w);
                show_match(w);
            }
            gui_redraw(w);
            break;
        }
        if (k == 0x1B && bw->find) {
            bw->find = 0;
            gui_redraw(w);
            break;
        }
        if (k == 0x0C || (ctrl && (k == 'l' || k == 'L'))) {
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
        if (k == KEY_F1 + 4 || ((e->mods & MOD_CTRL) && (k == 'r' || k == 'R'))) {
            press(w, B_RELOAD);
            break;
        }
        if (b->addr_focus) {
            if (k == '\n') {
                char typed[URL_MAX];
                ksnprintf(typed, sizeof(typed), "%s", b->addr);
                b->addr_focus = 0;
                go_typed(w, typed);
            } else if (k == 0x1B) {
                b->addr_focus = 0;
                set_addr(b, b->url);
            } else {
                if (b->addr_all && (k == '\b' || (k >= 32 && k < 0x100))) {
                    b->addr_len = 0;
                    b->addr[0]  = '\0';
                }
                b->addr_all = 0;
                type_into(b->addr, sizeof(b->addr), &b->addr_len, e);
            }
            gui_redraw(w);
            break;
        }
        /* Scripts: the page hears of the key; Enter in a field then submits only if they let it. */
        const int key_scripted = web_script_key(p, k, e->mods);
        if (p != NULL && p->focus != NULL) {
            char *v = field_value(p, p->focus);
            if (v != NULL) {
                int len = (int)strlen(v);
                if (k == '\n' && p->focus->tag != TAG_TEXTAREA) {
                    if (!key_scripted) {
                        submit(w, p->focus);
                    }
                    break;
                }
                if (k == '\n') {
                    if (len + 2 < 512) {
                        v[len++] = '\n', v[len] = '\0';
                    }
                } else if (k == 0x1B) {
                    p->focus = NULL;
                } else {
                    type_into(v, 512, &len, e);
                }
                gui_redraw(w);
                break;
            }
        }
        const int ph = page_h(w);
        switch (k) {
        case KEY_DOWN: scroll_to(w, b->scroll + 50); break;
        case KEY_UP: scroll_to(w, b->scroll - 50); break;
        case KEY_PGDN: case ' ': scroll_to(w, b->scroll + ph - 60); break;
        case KEY_PGUP: scroll_to(w, b->scroll - ph + 60); break;
        case KEY_HOME: scroll_to(w, 0); break;
        case KEY_END: scroll_to(w, 1 << 30); break;
        case '\b': history_go(w, 0); break;
        default: break;
        }
        break;
    }
    default: break;
    }
    web_script_unlock(held);
}

/* Scripts: what the page's scripts ask of the browser (kernel/web/script.c), for the tab in front. */
static void script_requests(window_t *w)
{
    web_t    *b = W(w);
    page_t   *p = b->page;
    web_req_t r;
    while (p != NULL && b->page == p && web_script_request(p, &r)) {
        switch (r.type) {
        case WREQ_NAVIGATE: navigate(w, r.url, HTTP_GET, NULL, 1); break;
        case WREQ_NEW_TAB: tab_open(w, r.url, 0); return;
        case WREQ_SUBMIT: submit(w, r.node); break;
        case WREQ_SCROLL: scroll_to(w, r.y); break;
        case WREQ_TITLE: gui_set_title(w, p->doc.title[0] != '\0' ? p->doc.title : "Web"); gui_redraw(w); break;
        case WREQ_RELOAD: press(w, B_RELOAD); break;
        case WREQ_BACK: history_go(w, 0); return;
        case WREQ_FORWARD: history_go(w, 1); return;
        case WREQ_FOCUS:
            p->focus      = r.node;
            b->addr_focus = 0;
            gui_redraw(w);
            break;
        default: break;
        }
    }
    if (p != NULL && b->page == p && web_script_relaid(p)) {
        scroll_to(w, b->scroll);
        find_matches(w);
        b->hover_link = -1;
        gui_redraw(w);
    }
}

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
                placed              = 1;
            }
        }
        if (!placed) {
            surface_free(got[i].s);
        }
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

static void tick_tab(window_t *w, int front)
{
    web_t  *b = W(w);
    load_t *l = b->load;
    struct script *held = web_script_lock(b->page); /* Scripts: the page holds still while it is ticked */
    if (l != NULL && l->done && l->page != NULL && l->page != b->page) {
        /* A page has come: it replaces the one shown. */
        sched_preempt_disable();
        page_t *p = l->page;
        sched_preempt_enable();
        free_page(b->page);
        web_script_unlock(held);
        held    = web_script_lock(p);
        b->page = p;
        web_script_attach(p, w);
        ksnprintf(b->url, sizeof(b->url), "%s", l->r.url[0] != '\0' ? l->r.url : l->url);
        b->secure   = l->r.secure;
        b->verified = l->r.verified;
        ksnprintf(b->trust, sizeof(b->trust), "%s", l->r.trust);
        b->scroll     = 0;
        b->hover_link = -1;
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
        scroll_to(w, b->scroll);
        gui_redraw(w);
    }
    adopt_images(w);
    if (l != NULL && l->phase == 3 && l->ngot == 0 && l->nfailed == 0) {
        /* All its pictures in: the loader is done with. */
        b->load = NULL;
        kfree(l->form);
        kfree(l);
        gui_redraw(w);
    }
    const uint64_t now = timer_now_ns() / 1000000;
    if (b->relayout && b->page != NULL && now - b->last_layout_ms > 250) {
        b->relayout       = 0;
        b->last_layout_ms = now;
        layout_page(b->page, page_w(w));
        scroll_to(w, b->scroll);
        if (front) {
            find_matches(w);
        }
        gui_redraw(w);
    }
    if (b->load != NULL && !b->load->done) {
        gui_redraw(w); /* the line under the toolbar grows; a tab's dot shows */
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
