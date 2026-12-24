/* Scripts in pages: the task that runs them, and how it and the desktop
 * share a page. The scripts themselves - the DOM, the events, the timers -
 * are dom.c's; this file is compiled without SSE, as the rest of the
 * kernel is, and is all the desktop and the page loader ever call.
 *
 * One task per page with scripts ("web-js"), at the shell's priority, with
 * a 512 KiB stack (a parser and natives recurse) and x87/SSE registers of
 * its own (sched_fpu_kernel). It runs the page's scripts while the page
 * loads, before its first layout, then lives on as the page's event loop:
 * it sleeps on a wait queue until the desktop hands it input, a timer
 * comes due, a fetch is answered, or the page is let go.
 *
 * The page between two tasks. The desktop draws the page, lays it out
 * when the window changes, and edits its form fields as keys are typed;
 * the script task changes its tree. A recursive lock per page keeps them
 * apart: the desktop takes it around everything it does with the page,
 * and the script task holds it while scripts run - but the engine calls
 * dom.c back every thousand or so instructions, and if the desktop is
 * waiting there, the lock is let go and taken back. Scripts only ever see
 * the tree between their own steps, and every DOM operation finishes
 * before the next step, so the desktop always finds a whole tree; its
 * wait is a step's length, not a script's. The desktop has the higher
 * priority, so letting go hands it the CPU at once.
 *
 * Input and requests cross in two rings, taken with interrupts closed
 * for the few instructions a push or a pop is: the desktop's events to
 * the scripts (a click, a key, the window resized), and the scripts' asks
 * of the browser (go to this address, submit this form, scroll there),
 * which the browser's tick takes - a link's or a form's default waits for
 * the scripts to say whether they prevent it.
 *
 * Fetches go out on tasks of their own, plain kernel tasks without any
 * registers, which only send the request and queue the answer: a script's
 * fetch() never blocks its page, and nothing but the script task touches
 * the engine's heap.
 *
 * Letting a page go (navigating, closing the tab) never waits: the
 * desktop marks it stopped and hands it over, and the script task ends
 * its script - the engine's interrupt stops even a loop that never yields
 * - frees everything the realm held, waits for its fetches to come back,
 * and frees the page itself.
 *
 * Off switch: ~/.config/web/scripts may say "off" (no scripts anywhere),
 * or "off example.com" for one site; read at each load. */

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/gui.h>
#include <kernel/heap.h>
#include <kernel/input.h>
#include <kernel/nysh.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#include "script.h"

#define SCRIPT_STACK (512 * 1024)
#define SETTINGS     NYSH_HOME "/.config/web/scripts"

/* -- the lock ------------------------------------------------------------------------------------- */

static void plock_take(plock_t *l)
{
    const uint32_t me    = sched_current_id();
    const uint64_t flags = irq_save();
    while (l->depth > 0 && l->owner != me) {
        l->waiting++;
        sched_wait(&l->q, 0);
        l->waiting--;
    }
    l->owner = me;
    l->depth++;
    irq_restore(flags);
}

/* 1 if that was the last hold of a lock whose script was let go of meanwhile: the caller frees it. */
static int plock_give(plock_t *l)
{
    const uint64_t flags = irq_save();
    const int      free  = --l->depth == 0;
    const int      woken = free && l->waiting > 0;
    const int      gone  = free && l->orphan;
    irq_restore(flags);
    if (woken) {
        sched_wake_all(&l->q);
    }
    return gone;
}

void script_lock(script_t *s)
{
    plock_take(&s->lock);
}

void script_unlock(script_t *s)
{
    plock_give(&s->lock);
}

int script_wanted(script_t *s)
{
    return s->lock.waiting > 0;
}

int script_drop(script_t *s)
{
    plock_t       *l     = &s->lock;
    const uint64_t flags = irq_save();
    const int      depth = l->depth;
    l->depth             = 0;
    const int woken      = l->waiting > 0;
    irq_restore(flags);
    if (woken) {
        sched_wake_all(&l->q);
    }
    return depth;
}

void script_drop_mine(script_t *s)
{
    /* Not if the fault came while it was let go: the desktop may hold it. */
    if (s->lock.depth > 0 && s->lock.owner == sched_current_id()) {
        script_drop(s);
    }
}

void script_retake(script_t *s, int depth)
{
    plock_t       *l     = &s->lock;
    const uint32_t me    = sched_current_id();
    const uint64_t flags = irq_save();
    while (l->depth > 0 && l->owner != me) {
        l->waiting++;
        sched_wait(&l->q, 0);
        l->waiting--;
    }
    l->owner = me;
    l->depth = depth > 0 ? depth : 1;
    irq_restore(flags);
}

/* The engine's interrupt, when the desktop waits: it has the page now, and
 * the CPU (it has the higher priority) until it lets go. */
void script_yield(script_t *s)
{
    if (s->lock.waiting == 0) {
        return;
    }
    const int depth = script_drop(s);
    sched_yield();
    script_retake(s, depth);
}

/* -- settings ------------------------------------------------------------------------------------- */

/* Scripts on for this address? */
static int scripts_allowed(const char *url)
{
    char    *data = NULL;
    uint64_t len  = 0;
    if (vfs_read_file(SETTINGS, NULL, &data, &len) != VFS_OK) {
        return 1;
    }
    url_t u;
    const int have_host = url_parse(url, &u);
    int       allowed   = 1;
    for (char *line = data; line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        *end = '\0';
        while (*line == ' ' || *line == '\t') {
            line++;
        }
        if (strncmp(line, "off", 3) == 0) {
            const char *host = line + 3;
            while (*host == ' ' || *host == '\t') {
                host++;
            }
            if (*host == '\0') {
                allowed = 0;
            } else if (have_host) {
                /* The site or one of its subdomains. */
                const size_t hl = strlen(host), ul = strlen(u.host);
                if (ul >= hl && strcmp(u.host + ul - hl, host) == 0 && (ul == hl || u.host[ul - hl - 1] == '.')) {
                    allowed = 0;
                }
            }
        }
        line = end + 1;
    }
    kfree(data);
    return allowed;
}

static int has_scripts(const node_t *n)
{
    for (const node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type != NODE_ELEMENT) {
            continue;
        }
        if (c->tag == TAG_SCRIPT) {
            return 1;
        }
        /* An on... attribute is a script too. */
        for (const attr_t *a = c->attrs; a != NULL; a = a->next) {
            if (a->name[0] == 'o' && a->name[1] == 'n' && a->name[2] != '\0') {
                return 1;
            }
        }
        if (has_scripts(c)) {
            return 1;
        }
    }
    return 0;
}

/* -- the task -------------------------------------------------------------------------------------- */

static void script_task(void *arg)
{
    script_t *s = arg;
    if (!sched_fpu_kernel() || !sched_fpu_mine()) {
        /* No registers: the engine may not run. The page goes on without scripts. */
        serial_puts("[web] no memory for a script task's registers\n");
        s->ready = 1;
        sched_wake_all(&s->ready_q);
    } else {
        dom_main(s);
    }
    /* Ended: by the page being let go, or because the realm could not be made. */
    s->ready = 1;
    sched_wake_all(&s->ready_q);
    while (s->fetching > 0) {
        sched_sleep(timer_ms_to_ticks(20));
    }
    while (s->done != NULL) {
        sfetch_t *f = s->done;
        s->done     = f->next;
        http_free(&f->r);
        kfree(f->headers);
        kfree(f->body);
        kfree(f);
    }
    const uint64_t flags = irq_save();
    s->alive             = 0;
    const int stopped    = s->stop;
    irq_restore(flags);
    if (stopped) {
        /* The page is ours to free: nobody else has it any more, once the
         * desktop, which may have let it go from inside a hold of its own,
         * has finished with that hold. */
        plock_take(&s->lock);
        page_t *p = s->page;
        p->script = NULL;
        if (s->free_page != NULL) {
            s->free_page(p);
        }
        kfree(s);
    }
    sched_exit();
}

int web_script_begin(page_t *p, css_t *css, const char *url)
{
    if (p == NULL || p->doc.root == NULL || !has_scripts(p->doc.root) || !scripts_allowed(url)) {
        return 0;
    }
    script_t *s = kzalloc(sizeof(script_t));
    if (s == NULL) {
        return 0;
    }
    s->page  = p;
    s->css   = css;
    ksnprintf(s->url, sizeof(s->url), "%s", url);
    s->alive = 1;
    p->script = s;
    s->task   = sched_create_sized("web-js", script_task, s, SCHED_PRIO_SHELL, SCRIPT_STACK);
    if (s->task < 0) {
        p->script = NULL;
        kfree(s);
        return 0;
    }
    /* The scripts run at load, then the page is ours again - unless they
     * take too long, in which case it is laid out as it stands (the script
     * task lets go of the lock when asked). */
    const uint64_t until = timer_ticks() + timer_ms_to_ticks(15000);
    for (;;) {
        const uint64_t flags = irq_save();
        if (s->ready || timer_ticks() >= until) {
            irq_restore(flags);
            break;
        }
        sched_wait(&s->ready_q, until - timer_ticks());
        irq_restore(flags);
    }
    plock_take(&s->lock);
    return 1;
}

void web_script_end(page_t *p)
{
    if (p != NULL && p->script != NULL) {
        plock_give(&((script_t *)p->script)->lock);
    }
}

struct script *web_script_lock(page_t *p)
{
    if (p == NULL || p->script == NULL) {
        return NULL;
    }
    script_t *s = p->script;
    plock_take(&s->lock);
    return s;
}

void web_script_unlock(struct script *s)
{
    if (s != NULL && plock_give(&s->lock)) {
        kfree(s);
    }
}

void web_script_attach(page_t *p, struct window *w)
{
    if (p != NULL && p->script != NULL) {
        script_t *s = p->script;
        plock_take(&s->lock);
        s->win = w;
        plock_give(&s->lock);
    }
}

int web_script_release(page_t *p, void (*free_page)(page_t *p))
{
    if (p == NULL || p->script == NULL) {
        return 0;
    }
    script_t *s = p->script;
    plock_take(&s->lock);
    s->win          = NULL;
    s->free_page    = free_page;
    uint64_t flags  = irq_save();
    const int alive = s->alive;
    if (alive) {
        s->stop = 1;
    }
    irq_restore(flags);
    if (alive) {
        plock_give(&s->lock);
        sched_wake_all(&s->wake);
        return 1;
    }
    /* Its task has already ended: the page is the caller's, and this is
     * freed here - or, if the caller holds it, when that hold ends. */
    p->script = NULL;
    if (s->lock.depth > 1) {
        s->lock.orphan = 1;
        plock_give(&s->lock);
    } else {
        kfree(s);
    }
    return 0;
}

/* -- input and requests ----------------------------------------------------------------------- */

static int push_event(script_t *s, const web_event_t *e)
{
    const uint64_t flags = irq_save();
    const uint32_t next  = (s->ev_tail + 1) % SEV_MAX;
    int            ok    = 0;
    if (next != s->ev_head) {
        s->ev[s->ev_tail] = *e;
        s->ev_tail        = next;
        ok                = 1;
    }
    irq_restore(flags);
    if (ok) {
        sched_wake_all(&s->wake);
    }
    return ok;
}

int web_script_event(page_t *p, const web_event_t *e)
{
    if (p == NULL || p->script == NULL || !((script_t *)p->script)->alive) {
        return 0;
    }
    return push_event(p->script, e);
}

/* The element a press at (x, y) lands on: the last drawn there, which is the one on top. */
static node_t *node_at(const page_t *p, int x, int y)
{
    return layout_node_at(p, x, y); /* a text's element, not the text */
}

int web_script_click(page_t *p, int x, int y, node_t *field, int link, int mods)
{
    if (p == NULL || p->script == NULL || !((script_t *)p->script)->alive) {
        return 0;
    }
    web_event_t e;
    memset(&e, 0, sizeof(e));
    e.type   = WEV_CLICK;
    e.x      = x;
    e.y      = y;
    e.mods   = mods;
    e.field  = field;
    e.target = field != NULL ? field : node_at(p, x, y);
    if (link >= 0 && link < p->nlinks) {
        if (e.target == NULL) {
            e.target = p->links[link].node;
        }
        ksnprintf(e.text, sizeof(e.text), "%s", p->links[link].href);
    }
    return web_script_event(p, &e);
}

/* A key's name, as KeyboardEvent.key says it. */
static void key_name(uint16_t k, char *out, size_t cap)
{
    static const struct {
        uint16_t    k;
        const char *name;
    } names[] = { { '\n', "Enter" }, { '\b', "Backspace" }, { '\t', "Tab" }, { 0x1B, "Escape" }, { ' ', " " },
                  { KEY_UP, "ArrowUp" }, { KEY_DOWN, "ArrowDown" }, { KEY_LEFT, "ArrowLeft" },
                  { KEY_RIGHT, "ArrowRight" }, { KEY_HOME, "Home" }, { KEY_END, "End" }, { KEY_DELETE, "Delete" },
                  { KEY_PGUP, "PageUp" }, { KEY_PGDN, "PageDown" }, { KEY_INSERT, "Insert" },
                  { KEY_SHIFT_TAB, "Tab" } };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (names[i].k == k) {
            ksnprintf(out, cap, "%s", names[i].name);
            return;
        }
    }
    if (k >= KEY_F1 && k < KEY_F1 + 12) {
        ksnprintf(out, cap, "F%d", k - KEY_F1 + 1);
    } else if (k >= 32 && k < 0x7F) {
        ksnprintf(out, cap, "%c", (char)k);
    } else if (k >= 0x80 && k < 0x100) {
        /* Latin-1, as UTF-8. */
        ksnprintf(out, cap, "%c%c", (char)(0xC0 | (k >> 6)), (char)(0x80 | (k & 0x3F)));
    } else {
        ksnprintf(out, cap, "Unidentified");
    }
}

int web_script_key(page_t *p, uint16_t key, int mods)
{
    if (p == NULL || p->script == NULL || !((script_t *)p->script)->alive) {
        return 0;
    }
    web_event_t e;
    memset(&e, 0, sizeof(e));
    e.type   = WEV_KEYDOWN;
    e.key    = key;
    e.mods   = mods;
    e.target = p->focus;
    e.field  = p->focus;
    key_name(key, e.text, sizeof(e.text));
    return web_script_event(p, &e);
}

void web_script_loaded(page_t *p)
{
    web_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = WEV_LOAD;
    web_script_event(p, &e);
}

int script_next_event(script_t *s, web_event_t *e)
{
    const uint64_t flags = irq_save();
    int            got   = 0;
    if (s->ev_head != s->ev_tail) {
        *e         = s->ev[s->ev_head];
        s->ev_head = (s->ev_head + 1) % SEV_MAX;
        got        = 1;
    }
    irq_restore(flags);
    return got;
}

void script_request(script_t *s, const web_req_t *r)
{
    const uint64_t flags = irq_save();
    const uint32_t next  = (s->req_tail + 1) % SREQ_MAX;
    if (next != s->req_head) {
        s->req[s->req_tail] = *r;
        s->req_tail         = next;
    }
    irq_restore(flags);
    input_gui_wake();
}

int web_script_request(page_t *p, web_req_t *r)
{
    if (p == NULL || p->script == NULL) {
        return 0;
    }
    script_t      *s     = p->script;
    const uint64_t flags = irq_save();
    int            got   = 0;
    if (s->req_head != s->req_tail) {
        *r          = s->req[s->req_head];
        s->req_head = (s->req_head + 1) % SREQ_MAX;
        got         = 1;
    }
    irq_restore(flags);
    return got;
}

int web_script_relaid(page_t *p)
{
    if (p == NULL || p->script == NULL) {
        return 0;
    }
    script_t *s = p->script;
    const int r = s->relaid;
    s->relaid   = 0;
    return r;
}

void web_script_scrolled(page_t *p, int scroll, int view_w, int view_h)
{
    if (p != NULL && p->script != NULL) {
        script_t *s = p->script;
        web_event_t e;
        memset(&e, 0, sizeof(e));
        const int moved = s->scroll_y != scroll, sized = s->view_w != view_w || s->view_h != view_h;
        const int first = s->view_w == 0;
        s->scroll_y = scroll;
        s->view_w   = view_w;
        s->view_h   = view_h;
        /* The scripts hear of it, once they have seen the window at all. */
        if (moved && !first) {
            e.type = WEV_SCROLL;
            web_script_event(p, &e);
        }
        if (sized && !first) {
            e.type = WEV_RESIZE;
            web_script_event(p, &e);
        }
    }
}

void script_redraw(script_t *s)
{
    /* Under the lock (the script task holds it), so the window is still there. */
    s->relaid = 1;
    if (s->win != NULL) {
        gui_redraw(s->win);
    }
    input_gui_wake();
}

/* -- the console ----------------------------------------------------------------------------------- */

void script_console(script_t *s, int level, const char *text, size_t n)
{
    static const char *const names[] = { "log", "info", "warn", "error", "debug" };
    /* Into the page's console, a line at a time. */
    const char *p = text, *e = text + n;
    while (p < e) {
        const char *q = p;
        while (q < e && *q != '\n') {
            q++;
        }
        const uint64_t flags = irq_save();
        const uint32_t at    = s->con_next;
        s->con_next          = (s->con_next + 1) % CON_LINES;
        if (s->con_count < CON_LINES) {
            s->con_count++;
        }
        size_t k = (size_t)(q - p) < CON_LINE - 1 ? (size_t)(q - p) : CON_LINE - 1;
        memcpy(s->con[at].text, p, k);
        s->con[at].text[k] = '\0';
        s->con[at].level   = (uint8_t)level;
        irq_restore(flags);
        p = q + 1;
    }
    /* And the serial log, where a page's errors can be read from outside. */
    char line[220];
    size_t k = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
    memcpy(line, text, k);
    line[k] = '\0';
    for (size_t i = 0; i < k; i++) {
        if (line[i] == '\n') {
            line[i] = ' ';
        }
    }
    serial_printf("[web] console.%s: %s\n", names[level >= 0 && level <= 4 ? level : 0], line);
}

int web_script_console(page_t *p, int i, char *out, size_t cap, int *level)
{
    if (p == NULL || p->script == NULL || cap == 0) {
        return 0;
    }
    script_t      *s     = p->script;
    const uint64_t flags = irq_save();
    int            got   = 0;
    if (i >= 0 && (uint32_t)i < s->con_count) {
        const uint32_t at = (s->con_next + CON_LINES - s->con_count + (uint32_t)i) % CON_LINES;
        ksnprintf(out, cap, "%s", s->con[at].text);
        if (level != NULL) {
            *level = s->con[at].level;
        }
        got = 1;
    }
    irq_restore(flags);
    return got;
}

/* -- waiting --------------------------------------------------------------------------------------- */

void script_wait(script_t *s, uint64_t ms)
{
    const uint64_t flags = irq_save();
    if (!s->stop && s->ev_head == s->ev_tail && s->done == NULL) {
        sched_wait(&s->wake, ms > 0 ? (timer_ms_to_ticks(ms) > 0 ? timer_ms_to_ticks(ms) : 1) : 0);
    }
    irq_restore(flags);
}

/* -- fetches ---------------------------------------------------------------------------------------- */

static void fetch_task(void *arg)
{
    sfetch_t   *f = arg;
    script_t   *s = f->s;
    /* As the browser's own requests go (fetch.c): the cookie jar on every
     * hop of a redirect, Referer and Origin as from the page. */
    fetch_req_t q;
    memset(&q, 0, sizeof(q));
    q.method       = f->method[0] != '\0' ? f->method : NULL;
    q.url          = f->url;
    q.headers      = f->headers;
    q.body         = f->body;
    q.body_len     = f->body_len;
    q.content_type = f->ctype[0] != '\0' ? f->ctype : NULL;
    q.site         = s->url;
    q.max          = (size_t)16 << 20;
    q.timeout_ms   = 20000;
    f->failed      = web_fetch(&q, &f->r) != 0;
    const uint64_t flags = irq_save();
    f->next  = NULL;
    /* At the end of the list, so answers come in the order they came. */
    sfetch_t **pp = &s->done;
    while (*pp != NULL) {
        pp = &(*pp)->next;
    }
    *pp = f;
    s->fetching--;
    irq_restore(flags);
    sched_wake_all(&s->wake);
    sched_exit();
}

int script_fetch(script_t *s, sfetch_t *f)
{
    f->s = s;
    const uint64_t flags = irq_save();
    s->fetching++;
    irq_restore(flags);
    if (sched_create("web-fetch", fetch_task, f, SCHED_PRIO_SHELL) < 0) {
        const uint64_t g = irq_save();
        s->fetching--;
        irq_restore(g);
        return -1;
    }
    return 0;
}

sfetch_t *script_fetch_done(script_t *s)
{
    const uint64_t flags = irq_save();
    sfetch_t      *f     = s->done;
    if (f != NULL) {
        s->done = f->next;
    }
    irq_restore(flags);
    return f;
}
