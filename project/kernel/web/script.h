/* What script.c (the desktop's side, without SSE) and dom.c (the script
 * task's, with it) share about a page with scripts. Nothing here is a
 * double, so both may include it. See include/kernel/web.h. */
#ifndef NYRF_WEB_SCRIPT_H
#define NYRF_WEB_SCRIPT_H

#include <kernel/http.h>
#include <kernel/sched.h>
#include <kernel/web.h>

#define SEV_MAX    64
#define SREQ_MAX   16
#define CON_LINES  200
#define CON_LINE   240

/* Internal events, besides web.h's. */
#define WEV_LOAD 100

/* A lock a task may take again while it holds it, and that knows whether
 * anyone is waiting for it - the script task looks, and lets go. */
typedef struct {
    volatile uint32_t owner;
    volatile int      depth;
    volatile int      waiting;
    volatile int      orphan; /* let go of while held: freed when the last hold ends */
    waitq_t           q;
} plock_t;

/* A request made on its own task, so a script's fetch() never holds up
 * the page: filled in by dom.c, sent by a plain kernel task (no SSE), its
 * answer handed back on the script's list. */
typedef struct sfetch {
    struct sfetch  *next;
    struct script  *s;
    int             id;
    char            method[12];
    char            url[URL_MAX];
    char           *headers;
    char           *body;
    size_t          body_len;
    char            ctype[96];
    http_response_t r;
    int             failed;
    int             kind; /* dom.c's: fetch, XMLHttpRequest, a script, a picture */
    void           *node; /* a script's element, for kind 1 */
} sfetch_t;

typedef struct script {
    page_t        *page;
    css_t         *css;
    char           url[URL_MAX];
    plock_t        lock;
    waitq_t        wake;           /* the script task waits here for something to do */
    volatile int   stop;           /* the page is let go: stop, free it, end */
    volatile int   alive;          /* the script task is running */
    volatile int   ready;          /* the scripts run at load have run */
    waitq_t        ready_q;
    void         (*free_page)(page_t *p);
    struct window *win;            /* under the lock */
    int            task;

    /* The desktop's input, to the scripts: a ring, taken with interrupts closed. */
    web_event_t        ev[SEV_MAX];
    volatile uint32_t  ev_head, ev_tail;
    /* The scripts' requests, to the browser. */
    web_req_t          req[SREQ_MAX];
    volatile uint32_t  req_head, req_tail;
    volatile int       relaid;
    volatile int       scroll_y, view_w, view_h;

    /* The page's console: the last CON_LINES lines. */
    struct {
        char    text[CON_LINE];
        uint8_t level;
    } con[CON_LINES];
    volatile uint32_t con_next, con_count;

    /* Fetches answered, for the script task to take. */
    sfetch_t         *done;
    volatile int      fetching;    /* fetch tasks still out */

    void             *dom;         /* dom.c's, on the script task alone */
} script_t;

/* script.c, for dom.c. */
void script_lock(script_t *s);
void script_unlock(script_t *s);
int  script_wanted(script_t *s);              /* someone waits for the lock */
void script_yield(script_t *s);               /* let whoever waits have it, then take it back */
int  script_drop(script_t *s);                /* let go however deep it is held: the depth */
void script_retake(script_t *s, int depth);
void script_drop_mine(script_t *s);           /* after a fault: every hold this task has, let go */
int  script_next_event(script_t *s, web_event_t *e);
void script_request(script_t *s, const web_req_t *r);
void script_console(script_t *s, int level, const char *text, size_t n);
void script_wait(script_t *s, uint64_t ms);   /* until something to do, or ms (0: no limit) */
int  script_fetch(script_t *s, sfetch_t *f);  /* a task sends it: 0, or -1 if none could start */
sfetch_t *script_fetch_done(script_t *s);     /* an answered one, or NULL */
void script_redraw(script_t *s);              /* the window draws the page again soon */

/* dom.c, run by the script task once it has registers: until the page is let go. */
void dom_main(script_t *s);

#endif /* NYRF_WEB_SCRIPT_H */
