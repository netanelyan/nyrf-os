/* What Web's files share: app_web.c (the window), web_pages.c (pages of its
 * own) and web_store.c (what it remembers). */
#ifndef NYRF_GUI_WEB_PRIV_H
#define NYRF_GUI_WEB_PRIV_H

#include <kernel/http.h>
#include <kernel/vfs.h>
#include <kernel/web.h>

#define WEB_HOME "about:home"

/* -- web_pages.c: the browser's own pages --------------------------------------------------- */

/* about:home, about:history, about:cookies, about:downloads, about:blank:
 * kmalloc'd HTML and its length, or NULL if url is none of them. */
char *web_about_page(const char *url, size_t *len);
/* Why a page could not be opened, in words a person can act on. */
char *web_error_page(const char *url, const char *why, size_t *len);
/* A page whose certificate did not check out, before it is shown. */
char *web_cert_page(const char *url, const char *why, size_t *len);
/* A document's source, its lines numbered and its tags coloured. */
char *web_source_page(const char *url, const uint8_t *src, size_t n, size_t *len);
/* A picture, a text file: the browser's page around it. */
char *web_image_page(const char *url, size_t *len);
char *web_text_page(const uint8_t *text, size_t n, size_t *len);
/* The article in a page, alone, in clean type: the largest block of text. */
char *web_reader_page(const page_t *p, const char *url, size_t *len);
/* < & and " made entities. */
void  web_escape(char *out, size_t cap, const char *s);

/* -- web_store.c: history, bookmarks, zoom, downloads ----------------------------------------- */

void web_history_add(const char *url, const char *title);
void web_history_clear(void);
int  web_history_count(void);
/* The i-th visit, the latest first: 0 past the end. */
int  web_history_get(int i, char *url, size_t ucap, char *title, size_t tcap, uint64_t *when);

int  web_bookmarked(const char *url);
int  web_bookmark_toggle(const char *url, const char *title); /* 1 kept, 0 let go */
int  web_bookmark_count(void);
int  web_bookmark_get(int i, char *url, size_t ucap, char *title, size_t tcap);

/* What to offer under the address bar for what has been typed. */
#define SUGGEST_MAX 6
typedef struct {
    char url[URL_MAX];
    char title[96];
    int  bookmark;
} suggestion_t;
int web_suggest(const char *typed, suggestion_t *out, int max);

/* Percent, 100 when a site has none of its own. */
int  web_zoom_of(const char *url);
void web_zoom_keep(const char *url, int percent);

/* Hosts whose certificate the person chose to trust anyway, this session. */
void web_cert_allow(const char *host);
int  web_cert_allowed(const char *host);

/* Downloads, into ~/Downloads, each with what has come so far. */
enum { DL_RUNNING, DL_DONE, DL_FAILED, DL_STOPPED };
typedef struct {
    char         name[96];
    char         path[VFS_PATH_MAX];
    char         url[URL_MAX];
    volatile uint64_t got, total; /* total 0 if the server did not say */
    volatile int state;
    char         why[96];
    uint64_t     t0, t1;
    /* the writer's */
    vfs_node_t  *file;
    uint8_t     *buf;
    size_t       nbuf;
    volatile int stop;
} download_t;

/* A download of what a response's head describes: its file chosen and made. */
download_t *web_download_begin(const char *url, const char *head, const char *type);
int         web_download_write(download_t *d, const uint8_t *p, size_t n); /* nonzero: stop */
void        web_download_end(download_t *d, int ok, const char *why);
/* A download of url on a task of its own: a picture saved, a link with download. */
void        web_download_start(const char *url, const char *site);
int         web_download_count(void);
download_t *web_download_get(int i); /* the latest first */

#endif /* NYRF_GUI_WEB_PRIV_H */
