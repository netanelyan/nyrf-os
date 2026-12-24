/* Pages of Web's own: the start page, about:history, about:cookies,
 * about:downloads, the page for an address that could not be opened, the
 * warning before a page whose certificate did not check out, a document's
 * source, and the reader's view of an article. See web_priv.h.
 *
 * They are HTML like any other page, made here and handed to the same
 * engine, so they scroll, find, select and print as pages do. Their forms
 * and links point back at about: addresses - about:history?q=words to
 * search, about:cookies?forget=host - which the loader brings here again.
 *
 * The reader's view takes the element whose paragraphs hold the most text,
 * on the bet that the article is where the writing is, and writes it out
 * again with only the tags that carry meaning (paragraphs, headings, lists,
 * quotes, code, links, emphasis, pictures), under a style of its own. */

#include "web_priv.h"

#include <kernel/cookie.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/rtc.h>
#include <kernel/string.h>
#include <kernel/timer.h>

void web_escape(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; *s != '\0' && o + 7 < cap; s++) {
        if (*s == '<') {
            memcpy(out + o, "&lt;", 4), o += 4;
        } else if (*s == '>') {
            memcpy(out + o, "&gt;", 4), o += 4;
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

/* A growing page, so no list is cut short by a fixed buffer. */
typedef struct {
    char  *s;
    size_t n, cap;
    int    failed;
} buf_t;

static void put(buf_t *b, const char *s, size_t n)
{
    if (b->failed) {
        return;
    }
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 16384;
        while (cap < b->n + n + 1) {
            cap *= 2;
        }
        if (cap > (8u << 20)) {
            b->failed = 1;
            return;
        }
        char *ns = kmalloc(cap);
        if (ns == NULL) {
            b->failed = 1;
            return;
        }
        memcpy(ns, b->s, b->n);
        kfree(b->s);
        b->s   = ns;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = '\0';
}

static void puts_(buf_t *b, const char *s)
{
    put(b, s, strlen(s));
}

static void putf(buf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void putf(buf_t *b, const char *fmt, ...)
{
    char    tmp[3072];
    va_list ap;
    va_start(ap, fmt);
    const int n = kvsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    put(b, tmp, (size_t)(n < (int)sizeof(tmp) ? n : (int)sizeof(tmp) - 1));
}

static void put_escaped(buf_t *b, const char *s, size_t n)
{
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        const char *e = s[i] == '<' ? "&lt;" : s[i] == '>' ? "&gt;" : s[i] == '&' ? "&amp;" : s[i] == '"' ? "&quot;" : NULL;
        if (e != NULL) {
            put(b, s + from, i - from);
            puts_(b, e);
            from = i + 1;
        }
    }
    put(b, s + from, n - from);
}

static char *done(buf_t *b, size_t *len)
{
    if (b->failed) {
        kfree(b->s);
        return NULL;
    }
    *len = b->n;
    return b->s;
}

static const char style[] =
    "body{background:#f3f4f8;margin:0;color:#1d2027}"
    ".w{max-width:760px;margin:0 auto;padding:48px 24px 60px}"
    "h1{font-size:30px;margin:0 0 6px}"
    ".sub{color:#6c7180;margin:0 0 24px}"
    ".day{font-weight:600;color:#4f5563;margin:26px 0 6px;font-size:14px}"
    ".row{background:#fff;border:1px solid #e1e4eb;border-radius:10px;padding:9px 14px;margin:0 0 6px}"
    ".t{color:#9aa0ad;font-size:13px;display:inline-block;width:52px}"
    ".u{color:#9aa0ad;font-size:13px}"
    "a{color:#2b63d9;text-decoration:none}"
    ".btn{display:inline-block;background:#fff;border:1px solid #d7dae2;border-radius:8px;padding:6px 14px;"
    "color:#1d2027;margin:0 6px 0 0}"
    ".danger{color:#c0392b}"
    ".bar{background:#e4e6ec;border-radius:4px;height:6px;margin:6px 0 0}"
    ".fill{background:#2b63d9;border-radius:4px;height:6px}";

static void head(buf_t *b, const char *title)
{
    putf(b, "<!doctype html><html><head><meta charset=utf-8><title>%s</title><style>%s</style></head>"
            "<body><div class=w>",
         title, style);
}

/* A query parameter of an about: address, %-escapes and + undone. */
static int param(const char *url, const char *name, char *out, size_t cap)
{
    const char *q = strchr(url, '?');
    const size_t nl = strlen(name);
    for (const char *p = q; p != NULL && *p != '\0';) {
        p++;
        if (strncmp(p, name, nl) == 0 && p[nl] == '=') {
            size_t o = 0;
            for (p += nl + 1; *p != '\0' && *p != '&' && o + 1 < cap; p++) {
                if (*p == '+') {
                    out[o++] = ' ';
                } else if (*p == '%' && p[1] != '\0' && p[2] != '\0') {
                    int v = 0;
                    for (int k = 1; k <= 2; k++) {
                        const char c = p[k];
                        v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
                    }
                    out[o++] = (char)v;
                    p += 2;
                } else {
                    out[o++] = *p;
                }
            }
            out[o] = '\0';
            return 1;
        }
        p = strchr(p, '&');
    }
    out[0] = '\0';
    return 0;
}

/* -- the start page ---------------------------------------------------------------------------- */

static char *home_page(size_t *len)
{
    buf_t b = { 0 };
    puts_(&b,
          "<!doctype html><html><head><title>New Tab</title><style>"
          "body{background:#f3f4f8;margin:0;color:#1d2027}"
          ".wrap{max-width:700px;margin:0 auto;padding:86px 24px 40px;text-align:center}"
          "h1{font-size:44px;font-weight:700;margin:0 0 10px;color:#22252e}"
          ".sub{color:#6c7180;margin:0 0 30px;font-size:16px}"
          "form{margin:0 0 40px}"
          ".tiles{margin:0 0 28px}"
          ".tiles a{display:inline-block;background:#ffffff;border:1px solid #dfe2ea;border-radius:12px;"
          "padding:14px 20px;margin:6px;color:#22252e;text-decoration:none;font-weight:600}"
          ".foot{color:#9aa0ad;font-size:13px}.foot a{color:#6c7180}"
          "</style></head><body><div class=wrap>"
          "<h1>Where to?</h1>"
          "<p class=sub>Search the web, or type an address in the bar above.</p>"
          "<form action=\"https://lite.duckduckgo.com/lite/\" method=get>"
          "<input name=q size=44 placeholder=\"Search with DuckDuckGo\"> <input type=submit value=Search></form>");
    const int nb = web_bookmark_count();
    if (nb > 0) {
        puts_(&b, "<p class=sub style=\"margin:0 0 10px;font-weight:600\">Bookmarks</p><div class=tiles>");
        for (int i = 0; i < nb && i < 60; i++) {
            char url[URL_MAX], title[200], eu[URL_MAX * 2], et[400];
            if (web_bookmark_get(i, url, sizeof(url), title, sizeof(title))) {
                web_escape(eu, sizeof(eu), url);
                web_escape(et, sizeof(et), title);
                putf(&b, "<a href=\"%s\">%.60s</a>", eu, et);
            }
        }
        puts_(&b, "</div>");
    }
    puts_(&b,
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
          "<p class=foot><a href=\"about:history\">History</a> &middot; <a href=\"about:downloads\">Downloads</a>"
          " &middot; <a href=\"about:cookies\">Cookies</a> &middot; no scripts &middot; TLS 1.3 and 1.2, certificates checked</p>"
          "</div></body></html>");
    return done(&b, len);
}

/* -- history --------------------------------------------------------------------------------- */

static void day_name(uint64_t t, char *out, size_t cap)
{
    static const char *const months[] = { "January", "February", "March", "April", "May", "June", "July",
                                          "August", "September", "October", "November", "December" };
    const int64_t zone = (int64_t)timer_zone() * 60;
    rtc_time_t    d, today;
    rtc_from_unix((uint64_t)((int64_t)t + zone), &d);
    rtc_from_unix((uint64_t)((int64_t)timer_unix_time() + zone), &today);
    const int64_t days = (int64_t)(timer_unix_time() + (uint64_t)zone) / 86400 - (int64_t)(t + (uint64_t)zone) / 86400;
    if (days == 0) {
        ksnprintf(out, cap, "Today");
    } else if (days == 1) {
        ksnprintf(out, cap, "Yesterday");
    } else {
        ksnprintf(out, cap, "%d %s %d", d.day, months[(d.month + 11) % 12], d.year);
    }
    (void)today;
}

static char *history_page(const char *url, size_t *len)
{
    char q[128], clear[8];
    param(url, "q", q, sizeof(q));
    if (param(url, "clear", clear, sizeof(clear))) {
        web_history_clear();
    }
    buf_t b = { 0 };
    head(&b, "History");
    char eq[400];
    web_escape(eq, sizeof(eq), q);
    const int n = web_history_count();
    putf(&b, "<h1>History</h1><p class=sub>%d visits are kept in ~/.config/web/history.</p>"
             "<form action=\"about:history\"><input name=q size=40 value=\"%s\" placeholder=\"Search the pages visited\"> "
             "<input type=submit value=Search> <a class=\"btn danger\" href=\"about:history?clear=1\">Clear history</a></form>",
         n, eq);
    char last_day[40] = "";
    int  shown        = 0;
    char prev[URL_MAX] = "";
    for (int i = 0; i < n && shown < 400; i++) {
        char     u[URL_MAX], t[200];
        uint64_t when;
        if (!web_history_get(i, u, sizeof(u), t, sizeof(t), &when) || strcmp(u, prev) == 0) {
            continue;
        }
        ksnprintf(prev, sizeof(prev), "%s", u);
        if (q[0] != '\0') {
            /* Both the address and the title, case-blind. */
            int hit = 0;
            for (int pass = 0; pass < 2 && !hit; pass++) {
                const char *hay = pass == 0 ? u : t;
                for (int k = 0; hay[k] != '\0' && !hit; k++) {
                    size_t j = 0;
                    while (q[j] != '\0' && hay[k + j] != '\0' &&
                           (hay[k + j] | 0x20) == (q[j] | 0x20)) {
                        j++;
                    }
                    hit = q[j] == '\0';
                }
            }
            if (!hit) {
                continue;
            }
        }
        char day[40];
        day_name(when, day, sizeof(day));
        if (strcmp(day, last_day) != 0) {
            putf(&b, "<div class=day>%s</div>", day);
            ksnprintf(last_day, sizeof(last_day), "%s", day);
        }
        rtc_time_t d;
        rtc_from_unix((uint64_t)((int64_t)when + (int64_t)timer_zone() * 60), &d);
        char eu[URL_MAX * 2], et[400], host[160];
        url_t pu;
        ksnprintf(host, sizeof(host), "%s", url_parse(u, &pu) ? pu.host : "file");
        web_escape(eu, sizeof(eu), u);
        web_escape(et, sizeof(et), t[0] != '\0' ? t : u);
        putf(&b, "<div class=row><span class=t>%02d:%02d</span><a href=\"%s\">%.90s</a> <span class=u>%s</span></div>",
             d.hour, d.minute, eu, et, host);
        shown++;
    }
    if (shown == 0) {
        puts_(&b, q[0] != '\0' ? "<p class=sub>Nothing visited matches.</p>" : "<p class=sub>Nothing visited yet.</p>");
    }
    puts_(&b, "</div></body></html>");
    return done(&b, len);
}

/* -- cookies ---------------------------------------------------------------------------------- */

static char *cookies_page(const char *url, size_t *len)
{
    char arg[160];
    if (param(url, "clear", arg, sizeof(arg))) {
        cookie_clear(NULL);
        web_cache_clear();
    } else if (param(url, "forget", arg, sizeof(arg)) && arg[0] != '\0') {
        cookie_clear(arg);
    }
    buf_t b = { 0 };
    head(&b, "Cookies");
    const int n = cookie_count();
    putf(&b, "<h1>Cookies</h1><p class=sub>%d cookies. The ones with an expiry are kept in ~/.config/web/cookies; "
             "the rest go when Web does. Clearing them signs you out everywhere.</p>"
             "<p><a class=\"btn danger\" href=\"about:cookies?clear=all\">Clear all cookies and the cache</a></p>",
         n);
    /* Grouped by domain, in the order they come. */
    char last[160] = "";
    for (int i = 0; i < n && i < 1500; i++) {
        char line[400];
        if (!cookie_describe(i, line, sizeof(line))) {
            break;
        }
        char *tab = strchr(line, '\t');
        if (tab == NULL) {
            continue;
        }
        *tab              = '\0';
        const char *dom   = line[0] == '.' ? line + 1 : line;
        char       *rest  = tab + 1;
        char       *tab2  = strchr(rest, '\t');
        char       *what  = tab2 != NULL ? tab2 + 1 : rest;
        char       *tab3  = strchr(what, '\t');
        const char *flags = "";
        if (tab3 != NULL) {
            *tab3 = '\0';
            flags = tab3 + 1;
        }
        if (strcmp(dom, last) != 0) {
            char ed[400];
            web_escape(ed, sizeof(ed), dom);
            putf(&b, "<div class=day>%s &nbsp;<a class=u href=\"about:cookies?forget=%s\">forget</a></div>", ed, ed);
            ksnprintf(last, sizeof(last), "%s", dom);
        }
        char ew[600], ef[100];
        web_escape(ew, sizeof(ew), what);
        web_escape(ef, sizeof(ef), flags);
        putf(&b, "<div class=row><code>%.120s</code> <span class=u>%s</span></div>", ew, ef);
    }
    puts_(&b, "</div></body></html>");
    return done(&b, len);
}

/* -- downloads -------------------------------------------------------------------------------- */

static void size_text(uint64_t n, char *out, size_t cap)
{
    if (n >= 1024 * 1024) {
        ksnprintf(out, cap, "%llu.%llu MB", (unsigned long long)(n / (1024 * 1024)),
                  (unsigned long long)(n % (1024 * 1024) * 10 / (1024 * 1024)));
    } else {
        ksnprintf(out, cap, "%llu KB", (unsigned long long)((n + 1023) / 1024));
    }
}

static char *downloads_page(size_t *len)
{
    buf_t b = { 0 };
    head(&b, "Downloads");
    puts_(&b, "<h1>Downloads</h1><p class=sub>Into ~/Downloads. "
              "<a href=\"file:///home/root/Downloads\">Open the folder</a></p>");
    const int n = web_download_count();
    for (int i = 0; i < n; i++) {
        download_t *d = web_download_get(i);
        if (d == NULL) {
            continue;
        }
        char got[32], total[32], en[300], eu[URL_MAX * 2], state[160];
        size_text(d->got, got, sizeof(got));
        size_text(d->total, total, sizeof(total));
        web_escape(en, sizeof(en), d->name);
        web_escape(eu, sizeof(eu), d->url);
        switch (d->state) {
        case DL_RUNNING:
            ksnprintf(state, sizeof(state), d->total > 0 ? "%s of %s" : "%s so far", got, total);
            break;
        case DL_DONE: ksnprintf(state, sizeof(state), "%s, done", got); break;
        case DL_STOPPED: ksnprintf(state, sizeof(state), "stopped at %s", got); break;
        default: ksnprintf(state, sizeof(state), "failed: %.100s", d->why); break;
        }
        putf(&b, "<div class=row><a href=\"file://%s\">%s</a> <span class=u>%s</span><br><span class=u>%.100s</span>",
             d->path, en, state, eu);
        if (d->state == DL_RUNNING && d->total > 0) {
            putf(&b, "<div class=bar><div class=fill style=\"width:%d%%\"></div></div>",
                 (int)(d->got * 100 / d->total));
        }
        puts_(&b, "</div>");
    }
    if (n == 0) {
        puts_(&b, "<p class=sub>Nothing downloaded yet.</p>");
    }
    puts_(&b, "</div></body></html>");
    return done(&b, len);
}

char *web_about_page(const char *url, size_t *len)
{
    if (strcmp(url, WEB_HOME) == 0 || strcmp(url, "about:newtab") == 0) {
        return home_page(len);
    }
    if (strncmp(url, "about:history", 13) == 0) {
        return history_page(url, len);
    }
    if (strncmp(url, "about:cookies", 13) == 0) {
        return cookies_page(url, len);
    }
    if (strncmp(url, "about:downloads", 15) == 0) {
        return downloads_page(len);
    }
    if (strcmp(url, "about:blank") == 0) {
        buf_t b = { 0 };
        puts_(&b, "<html><head><title></title></head><body></body></html>");
        return done(&b, len);
    }
    return NULL;
}

/* -- when it goes wrong --------------------------------------------------------------------- */

static int has(const char *s, const char *w)
{
    return strstr(s, w) != NULL;
}

char *web_error_page(const char *url, const char *why, size_t *len)
{
    const char *title = "This page could not be opened";
    const char *hint  = "Check the address, or try again in a moment.";
    if (has(why, "no such host") || has(why, "not found")) {
        title = "This site cannot be found";
        hint  = "The name did not resolve: check it for a typing mistake, and that the network is up.";
    } else if (has(why, "refused")) {
        title = "The connection was refused";
        hint  = "The computer is there, but nothing answers on that port.";
    } else if (has(why, "timed out") || has(why, "nothing")) {
        title = "The site took too long to answer";
        hint  = "It may be busy or down, or the network slow. Try again.";
    } else if (has(why, "TLS")) {
        title = "A secure connection could not be made";
        hint  = "The server and Web could not agree on TLS: the site may need something this browser does not speak.";
    } else if (has(why, "network is down") || has(why, "no route")) {
        title = "There is no network";
        hint  = "Web cannot reach the internet. The network panel in the top bar says why.";
    } else if (has(why, "not an http")) {
        title = "Web cannot open that kind of address";
        hint  = "It opens http, https, file and about addresses.";
    }
    buf_t b = { 0 };
    head(&b, title);
    char ew[300], eu[URL_MAX * 2];
    web_escape(ew, sizeof(ew), why);
    web_escape(eu, sizeof(eu), url);
    putf(&b, "<div style=\"padding-top:50px\"><h1>%s</h1><p class=sub>%s</p>"
             "<p class=u>%s</p><p class=u>%s</p><p><a class=btn href=\"%s\">Try again</a></p></div></div></body></html>",
         title, hint, ew, eu, eu);
    return done(&b, len);
}

char *web_cert_page(const char *url, const char *why, size_t *len)
{
    buf_t b = { 0 };
    head(&b, "Not verified");
    char ew[300], eu[URL_MAX * 2];
    web_escape(ew, sizeof(ew), why);
    web_escape(eu, sizeof(eu), url);
    putf(&b, "<div style=\"padding-top:50px\"><h1>This connection is not verified</h1>"
             "<p class=sub>The site's certificate did not check out: %s.</p>"
             "<p>Someone could be pretending to be the site, to read what you send it or change what it shows. "
             "Or the site may simply be set up wrongly. If you are not sure, go back.</p>"
             "<p class=u>%s</p>"
             "<p><a class=btn href=\"about:home\">Go back to safety</a> "
             "<a class=\"btn danger\" href=\"about:proceed?%s\">Open it anyway</a></p></div></div></body></html>",
         ew, eu, eu);
    return done(&b, len);
}

/* -- shown as they are ------------------------------------------------------------------------- */

char *web_image_page(const char *url, size_t *len)
{
    buf_t b = { 0 };
    char  eu[URL_MAX * 2];
    web_escape(eu, sizeof(eu), url);
    putf(&b, "<html><head><title>%s</title></head><body style=\"background:#1b1c21;margin:0\">"
             "<center><img src=\"%s\" style=\"max-width:100%%\"></center></body></html>",
         eu, eu);
    return done(&b, len);
}

char *web_text_page(const uint8_t *text, size_t n, size_t *len)
{
    buf_t b = { 0 };
    puts_(&b, "<html><body><pre style=\"white-space:pre-wrap\">");
    put_escaped(&b, (const char *)text, n);
    puts_(&b, "</pre></body></html>");
    return done(&b, len);
}

/* Source: numbered lines, tags in purple, attribute values in brown,
 * comments in grey - as plain colour spans, so the engine draws them. */
char *web_source_page(const char *url, const uint8_t *src, size_t n, size_t *len)
{
    buf_t b = { 0 };
    char  eu[URL_MAX * 2];
    web_escape(eu, sizeof(eu), url);
    putf(&b, "<html><head><title>Source of %s</title><style>"
             "body{margin:0;background:#fbfbfd}pre{margin:0;padding:12px 0;white-space:pre-wrap}"
             ".n{color:#b4b8c2}.tg{color:#8a3ab9}.at{color:#9a5b00}.cm{color:#8b919c}"
             "</style></head><body><pre>",
         eu);
    int    line = 1, in_tag = 0, in_comment = 0, quote = 0;
    size_t i    = 0;
    putf(&b, "<span class=n>%5d  </span>", line);
    while (i < n) {
        const char c = (char)src[i];
        if (c == '\n') {
            if (in_tag || in_comment) {
                puts_(&b, "</span>");
            }
            putf(&b, "\n<span class=n>%5d  </span>", ++line);
            if (in_tag || in_comment) {
                puts_(&b, in_comment ? "<span class=cm>" : "<span class=tg>");
            }
            i++;
            continue;
        }
        if (!in_tag && !in_comment && c == '<') {
            in_comment = i + 3 < n && src[i + 1] == '!' && src[i + 2] == '-' && src[i + 3] == '-';
            in_tag     = !in_comment;
            puts_(&b, in_comment ? "<span class=cm>&lt;" : "<span class=tg>&lt;");
            i++;
            continue;
        }
        if (in_comment) {
            if (c == '>' && i >= 2 && src[i - 1] == '-' && src[i - 2] == '-') {
                puts_(&b, "&gt;</span>");
                in_comment = 0;
            } else {
                put_escaped(&b, &c, 1);
            }
            i++;
            continue;
        }
        if (in_tag) {
            if (quote) {
                put_escaped(&b, &c, 1);
                if (c == quote) {
                    puts_(&b, "</span>");
                    quote = 0;
                }
            } else if (c == '"' || c == '\'') {
                quote = c;
                puts_(&b, "<span class=at>");
                put_escaped(&b, &c, 1);
            } else if (c == '>') {
                puts_(&b, "&gt;</span>");
                in_tag = 0;
            } else {
                put_escaped(&b, &c, 1);
            }
            i++;
            continue;
        }
        /* Plain text, up to the next tag or line. */
        size_t j = i;
        while (j < n && src[j] != '<' && src[j] != '\n') {
            j++;
        }
        put_escaped(&b, (const char *)src + i, j - i);
        i = j;
        if (b.failed || line > 200000) {
            break;
        }
    }
    puts_(&b, "</pre></body></html>");
    return done(&b, len);
}

/* -- the reader -------------------------------------------------------------------------------- */

static size_t text_len(const node_t *n, int depth)
{
    size_t k = 0;
    for (const node_t *c = n->first; c != NULL && depth < 40; c = c->next) {
        if (c->type == NODE_TEXT) {
            k += strlen(c->text);
        } else if (c->tag != TAG_SCRIPT && c->tag != TAG_STYLE && c->tag != TAG_NAV && c->tag != TAG_ASIDE &&
                   c->tag != TAG_FOOTER) {
            k += text_len(c, depth + 1);
        }
    }
    return k;
}

/* How much of a block is article: the text of the paragraphs straight in it. */
static void best_block(const node_t *n, const node_t **best, size_t *best_score, int depth)
{
    if (depth > 60) {
        return;
    }
    size_t score = 0;
    for (const node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_ELEMENT && (c->tag == TAG_P || c->tag == TAG_PRE || c->tag == TAG_BLOCKQUOTE)) {
            score += text_len(c, 0);
        }
    }
    if (score > *best_score) {
        *best_score = score;
        *best       = n;
    }
    for (const node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_ELEMENT && c->tag != TAG_SCRIPT && c->tag != TAG_STYLE && c->tag != TAG_NAV &&
            c->tag != TAG_FOOTER && c->tag != TAG_HEAD) {
            best_block(c, best, best_score, depth + 1);
        }
    }
}

static void write_clean(buf_t *b, const node_t *n, const char *base, int depth)
{
    for (const node_t *c = n->first; c != NULL && depth < 50 && !b->failed; c = c->next) {
        if (c->type == NODE_TEXT) {
            put_escaped(b, c->text, strlen(c->text));
            continue;
        }
        if (c->style != NULL && c->style->display == D_NONE) {
            continue;
        }
        const char *tag = NULL;
        switch (c->tag) {
        case TAG_P: case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: case TAG_UL:
        case TAG_OL: case TAG_LI: case TAG_BLOCKQUOTE: case TAG_PRE: case TAG_CODE: case TAG_EM: case TAG_STRONG:
        case TAG_B: case TAG_I: case TAG_FIGURE: case TAG_FIGCAPTION: case TAG_DL: case TAG_DT: case TAG_DD:
        case TAG_SUP: case TAG_SUB: case TAG_TABLE: case TAG_TR: case TAG_TD: case TAG_TH: case TAG_TBODY:
        case TAG_THEAD:
            tag = c->name;
            break;
        case TAG_BR: puts_(b, "<br>"); continue;
        case TAG_SCRIPT: case TAG_STYLE: case TAG_NAV: case TAG_FORM: case TAG_BUTTON: case TAG_INPUT:
        case TAG_SELECT: case TAG_TEXTAREA: case TAG_FOOTER: case TAG_ASIDE: case TAG_IFRAME: case TAG_SVG:
            continue;
        case TAG_IMG: {
            const char *src = node_attr(c, "src");
            char        abs[URL_MAX], ea[URL_MAX * 2];
            if (src != NULL && web_resolve(base, src, abs, sizeof(abs))) {
                web_escape(ea, sizeof(ea), abs);
                putf(b, "<img src=\"%s\">", ea);
            }
            continue;
        }
        case TAG_A: {
            const char *href = node_attr(c, "href");
            char        abs[URL_MAX], ea[URL_MAX * 2];
            if (href != NULL && web_resolve(base, href, abs, sizeof(abs))) {
                web_escape(ea, sizeof(ea), abs);
                putf(b, "<a href=\"%s\">", ea);
                write_clean(b, c, base, depth + 1);
                puts_(b, "</a>");
                continue;
            }
            break;
        }
        default: break;
        }
        if (tag != NULL) {
            putf(b, "<%s>", tag);
        }
        write_clean(b, c, base, depth + 1);
        if (tag != NULL) {
            putf(b, "</%s>", tag);
        }
    }
}

char *web_reader_page(const page_t *p, const char *url, size_t *len)
{
    if (p == NULL || p->doc.root == NULL) {
        return NULL;
    }
    const node_t *best  = NULL;
    size_t        score = 0;
    best_block(p->doc.root, &best, &score, 0);
    if (best == NULL || score < 200) {
        return NULL;
    }
    buf_t b = { 0 };
    char  et[400], eu[URL_MAX * 2];
    web_escape(et, sizeof(et), p->doc.title);
    web_escape(eu, sizeof(eu), url);
    putf(&b, "<!doctype html><html><head><meta charset=utf-8><title>%s</title><style>"
             "body{background:#f8f5ee;margin:0;color:#262420}"
             ".w{max-width:680px;margin:0 auto;padding:56px 28px 80px;font-size:19px;line-height:1.6}"
             "h1{font-size:34px;line-height:1.25;margin:0 0 8px}h2{font-size:25px;margin:34px 0 10px}"
             "h3{font-size:21px;margin:28px 0 8px}p{margin:0 0 18px}"
             "a{color:#7a4b12;text-decoration:underline}img{max-width:100%%;margin:10px 0}"
             "blockquote{margin:0 0 18px;padding:0 0 0 18px;border-left:3px solid #d8d0c0;color:#55504a}"
             "pre{background:#efe9dc;padding:12px;font-size:14px;border-radius:6px}"
             "figcaption{font-size:15px;color:#77716a}.src{font-size:14px;color:#9a948b;margin:0 0 30px}"
             "</style></head><body><div class=w><h1>%s</h1><p class=src><a href=\"%s\">%s</a></p>",
         et, et, eu, eu);
    write_clean(&b, best, p->doc.base, 0);
    puts_(&b, "</div></body></html>");
    return done(&b, len);
}
