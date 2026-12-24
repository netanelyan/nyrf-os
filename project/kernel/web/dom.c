/* The DOM: a page's tree as JavaScript sees it, and the script task's
 * event loop. Compiled with SSE (the Makefile's KERNEL_JS_CFLAGS) and run
 * only on a page's script task, which has registers of its own - see
 * kernel/web/script.c for the task and its lock, kernel/js/ for the engine.
 *
 * Two halves. In C, what needs the tree itself: a wrapper object for each
 * node scripts touch (kept in a table, so the same node is always the same
 * object, and so a node's wrapper - with the listeners and properties a
 * script hung on it - lives as long as the page); Node, Element, Text and
 * the document's properties and methods; attributes; inserting and
 * removing; innerHTML by html.c's parser; selectors for querySelector;
 * style and dataset as objects whose every property is the element's;
 * where things were laid out; and natives for time, timers, requests and
 * the browser. In JavaScript - /usr/share/web/dom.js, run in each realm
 * before the page's own scripts - the rest of what a browser offers, built
 * on those: events and their dispatch, on... handlers, timers' callbacks,
 * fetch and XMLHttpRequest, location and history, storage, cookies, URL,
 * and the small things pages expect to find.
 *
 * The loop (dom_main): run the page's scripts in order, each <script src>
 * fetched while the page is still loading; then DOMContentLoaded; then
 * wait for input from the desktop, timers, answers to requests, or the
 * page being let go, and run whatever came - each a turn, after which the
 * promise jobs run and, if the tree changed, the page is styled and laid
 * out again (no more often than the screen is drawn) and the window asked
 * to draw it.
 *
 * Every turn holds the page lock (script.c), which the engine's interrupt
 * hands to the desktop whenever it waits for it; the same hook ends a
 * script that runs too long, or one whose page has gone. */

#include <kernel/catch.h>
#include <kernel/fmt.h>
#include <kernel/cookie.h>
#include <kernel/gui.h>
#include <kernel/heap.h>
#include <kernel/js.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#include "script.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define ARG(i)       (i < argc ? argv[i] : JS_UNDEFINED)
#define PRELUDE      "/usr/share/web/dom.js"
#define STORAGE_DIR  NYSH_HOME "/.config/web/storage"
#define HEAP_LIMIT   ((size_t)96 << 20)
#define TURN_LIMIT_US 8000000ull /* a script that runs 8 s without returning is stopped */

typedef struct dtimer {
    int            id;
    uint64_t       due; /* ms, timer_now_ns() based */
    struct dtimer *next;
} dtimer_t;

typedef struct {
    script_t *s;
    page_t   *page;
    js_rt    *rt;
    /* node -> wrapper */
    node_t  **wkey;
    jsval    *wval;
    uint32_t  wcap, wcount;
    jsval     proto_node, proto_el, proto_text, proto_doc, proto_list;
    jsval     document;
    jsval     current_script;
    jsval     hook_input, hook_timer, hook_http, hook_storage; /* the prelude's */
    dtimer_t *timers;
    int       next_timer;
    int       dirty;          /* the tree or its styles changed: style and lay out again */
    int       layout_dirty;
    uint64_t  last_render_ms;
    uint64_t  turn_start_us;
    uint64_t  wall0_ms, mono0_ms;
    int       loading;        /* the scripts at load are running: <script src> waits for its text */
    int       nesting;        /* scripts running inside scripts (appendChild of a <script>) */
    int       pass;           /* at load: 0 the scripts in order, 1 the deferred */
    int       next_fetch;
    char      origin[200];
    char     *saved_storage;  /* localStorage as last written */
    uint32_t  id_gen;         /* the tree changed: getElementById's table is stale */
} dom_t;

static int node_named(js_rt *rt, void *ptr, const char *name, jsval *out);
static const js_class node_class    = { "Node", NULL, NULL, node_named, NULL, NULL, NULL };
static const js_class doc_class     = { "HTMLDocument", NULL, NULL, NULL, NULL, NULL, NULL };

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static dom_t *D(js_rt *rt)
{
    return js_rt_ctx(rt);
}

/* -- the host ------------------------------------------------------------------------------------ */

static void *h_alloc(size_t n)
{
    return kmalloc(n);
}

static void h_free(void *p)
{
    kfree(p);
}

static uint64_t h_now(void)
{
    /* The wall clock in ms: the RTC's seconds, moved on by the monotonic clock. */
    static uint64_t base_wall, base_mono;
    if (base_wall == 0) {
        base_wall = timer_unix_time() * 1000;
        base_mono = timer_now_ns() / 1000000;
    }
    return base_wall + timer_now_ns() / 1000000 - base_mono;
}

static uint64_t h_mono_us(void)
{
    return timer_now_ns() / 1000;
}

static int h_tz(void)
{
    return timer_zone();
}

static void h_print(void *ctx, int level, const char *s, size_t n)
{
    dom_t *d = ctx;
    if (d != NULL) {
        script_console(d->s, level, s, n);
    }
}

static uint32_t h_random(void)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return lo * 2654435761u ^ hi;
}

static int dom_interrupt(js_rt *rt, void *ctx)
{
    (void)rt;
    dom_t *d = ctx;
    if (d->s->stop) {
        return 1;
    }
    if (script_wanted(d->s)) {
        /* The desktop is waiting for the page: it has it now, for a moment. */
        script_yield(d->s);
    }
    if (timer_now_ns() / 1000 - d->turn_start_us > TURN_LIMIT_US) {
        static const char msg[] = "A script ran for 8 seconds without stopping, and was stopped.";
        script_console(d->s, JS_ERROR, msg, sizeof(msg) - 1);
        return 1;
    }
    return 0;
}

/* -- wrappers ------------------------------------------------------------------------------------- */

static uint32_t ptr_hash(const void *p)
{
    const uint64_t v = (uint64_t)(uintptr_t)p;
    return (uint32_t)((v >> 4) ^ (v >> 20)) * 2654435761u;
}

static void wmap_grow(dom_t *d)
{
    const uint32_t cap  = d->wcap ? d->wcap * 2 : 256;
    node_t       **keys = kzalloc(sizeof(node_t *) * cap);
    jsval         *vals = kmalloc(sizeof(jsval) * cap);
    if (keys == NULL || vals == NULL) {
        kfree(keys);
        kfree(vals);
        return;
    }
    for (uint32_t i = 0; i < d->wcap; i++) {
        if (d->wkey[i] != NULL) {
            uint32_t h = ptr_hash(d->wkey[i]) & (cap - 1);
            while (keys[h] != NULL) {
                h = (h + 1) & (cap - 1);
            }
            keys[h] = d->wkey[i];
            vals[h] = d->wval[i];
        }
    }
    kfree(d->wkey);
    kfree(d->wval);
    d->wkey = keys;
    d->wval = vals;
    d->wcap = cap;
}

static int is_fragment(const node_t *n)
{
    return n->type == NODE_ELEMENT && n->name != NULL && n->name[0] == '#';
}

#define COMMENT_MARK 0x434D /* a comment: a text node that says nothing, its checked field marked */

static int is_comment(const node_t *n)
{
    return n->type == NODE_TEXT && n->checked == COMMENT_MARK;
}

static jsval wrap(dom_t *d, node_t *n)
{
    if (n == NULL) {
        return JS_NULL;
    }
    if (d->wcount * 2 >= d->wcap) {
        wmap_grow(d);
    }
    uint32_t h = ptr_hash(n) & (d->wcap - 1);
    while (d->wkey[h] != NULL) {
        if (d->wkey[h] == n) {
            return d->wval[h];
        }
        h = (h + 1) & (d->wcap - 1);
    }
    const jsval proto = n->type == NODE_TEXT ? d->proto_text : d->proto_el;
    const jsval w     = js_new_host(d->rt, &node_class, n, proto);
    d->wkey[h]        = n;
    d->wval[h]        = w;
    d->wcount++;
    return w;
}

static void dom_mark(js_rt *rt, void *ctx)
{
    dom_t *d = ctx;
    if (d == NULL) {
        return;
    }
    for (uint32_t i = 0; i < d->wcap; i++) {
        if (d->wkey[i] != NULL) {
            js_mark(rt, d->wval[i]);
        }
    }
    js_mark(rt, d->proto_node);
    js_mark(rt, d->proto_el);
    js_mark(rt, d->proto_text);
    js_mark(rt, d->proto_doc);
    js_mark(rt, d->proto_list);
    js_mark(rt, d->document);
    js_mark(rt, d->current_script);
    js_mark(rt, d->hook_input);
    js_mark(rt, d->hook_timer);
    js_mark(rt, d->hook_http);
    js_mark(rt, d->hook_storage);
}

/* A form answers for its fields by name and id - form.q.value - as browsers' forms do. */
static int node_named(js_rt *rt, void *ptr, const char *name, jsval *out)
{
    const node_t *n = ptr;
    if (n->type != NODE_ELEMENT || n->tag != TAG_FORM || name[0] == '\0' || name[0] == '_') {
        return 0;
    }
    const node_t *c = n->first;
    while (c != NULL) {
        if (c->type == NODE_ELEMENT &&
            (c->tag == TAG_INPUT || c->tag == TAG_SELECT || c->tag == TAG_TEXTAREA || c->tag == TAG_BUTTON ||
             c->tag == TAG_FIELDSET)) {
            const char *nm = node_attr(c, "name"), *id = node_attr(c, "id");
            if ((nm != NULL && strcmp(nm, name) == 0) || (id != NULL && strcmp(id, name) == 0)) {
                *out = wrap(D(rt), (node_t *)c);
                return 1;
            }
        }
        if (c->first != NULL) {
            c = c->first;
            continue;
        }
        while (c != NULL && c != n && c->next == NULL) {
            c = c->parent;
        }
        if (c == NULL || c == n) {
            break;
        }
        c = c->next;
    }
    return 0;
}

static node_t *this_node(js_rt *rt, jsval v)
{
    node_t *n = js_host_ptr(v, &node_class);
    if (n == NULL) {
        js_throw_type(rt, "Illegal invocation");
    }
    return n;
}

static node_t *arg_node(jsval v)
{
    return js_host_ptr(v, &node_class);
}

/* -- the tree ------------------------------------------------------------------------------------ */

static void changed(dom_t *d)
{
    d->dirty = 1;
    d->id_gen++;
}

static char *dup_str(dom_t *d, const char *s, size_t n)
{
    return arena_strndup(&d->page->arena, s, n);
}

static node_t *new_element(dom_t *d, const char *name, size_t n)
{
    node_t *e = arena_alloc(&d->page->arena, sizeof(node_t));
    if (e == NULL) {
        return NULL;
    }
    char *nm = dup_str(d, name, n);
    for (char *c = nm; c != NULL && *c != '\0'; c++) {
        if (*c >= 'A' && *c <= 'Z') {
            *c = (char)(*c + 32);
        }
    }
    e->type = NODE_ELEMENT;
    e->tag  = (uint8_t)tag_of(name, n);
    e->name = nm != NULL ? nm : "";
    return e;
}

static node_t *new_text(dom_t *d, const char *s, size_t n)
{
    node_t *t = arena_alloc(&d->page->arena, sizeof(node_t));
    if (t == NULL) {
        return NULL;
    }
    t->type = NODE_TEXT;
    t->text = dup_str(d, s, n);
    return t;
}

static void detach(node_t *n)
{
    node_t *p = n->parent;
    if (p == NULL) {
        return;
    }
    node_t *prev = NULL;
    for (node_t *c = p->first; c != NULL && c != n; c = c->next) {
        prev = c;
    }
    if (prev == NULL) {
        p->first = n->next;
    } else {
        prev->next = n->next;
    }
    if (p->last == n) {
        p->last = prev;
    }
    n->parent = NULL;
    n->next   = NULL;
}

static int contains(const node_t *a, const node_t *b)
{
    for (; b != NULL; b = b->parent) {
        if (a == b) {
            return 1;
        }
    }
    return 0;
}

static void run_inserted_scripts(dom_t *d, node_t *n);

/* n into parent before ref (NULL: at the end). A fragment brings its children. */
static int insert(dom_t *d, node_t *parent, node_t *n, node_t *ref)
{
    if (contains(n, parent)) {
        js_throw(d->rt, js_new_error(d->rt, "Error", "HierarchyRequestError: the new child contains the parent"));
        return -1;
    }
    if (is_fragment(n)) {
        while (n->first != NULL) {
            node_t *c = n->first;
            if (insert(d, parent, c, ref) < 0) {
                return -1;
            }
        }
        return 0;
    }
    if (n == ref) {
        return 0;
    }
    detach(n);
    n->parent = parent;
    if (ref == NULL || ref->parent != parent) {
        if (parent->last != NULL) {
            parent->last->next = n;
        } else {
            parent->first = n;
        }
        parent->last = n;
    } else {
        node_t *prev = NULL;
        for (node_t *c = parent->first; c != NULL && c != ref; c = c->next) {
            prev = c;
        }
        n->next = ref;
        if (prev == NULL) {
            parent->first = n;
        } else {
            prev->next = n;
        }
    }
    changed(d);
    if (!is_fragment(parent)) {
        run_inserted_scripts(d, n);
    }
    return 0;
}

static node_t *clone(dom_t *d, const node_t *n, int deep)
{
    node_t *c = arena_alloc(&d->page->arena, sizeof(node_t));
    if (c == NULL) {
        return NULL;
    }
    c->type = n->type;
    c->tag  = n->tag;
    c->name = n->name;
    c->checked = n->checked;
    if (n->text != NULL) {
        c->text = dup_str(d, n->text, strlen(n->text));
    }
    attr_t **tail = &c->attrs;
    for (const attr_t *a = n->attrs; a != NULL; a = a->next) {
        attr_t *b = arena_alloc(&d->page->arena, sizeof(attr_t));
        if (b == NULL) {
            break;
        }
        b->name  = a->name;
        b->value = a->value;
        *tail    = b;
        tail     = &b->next;
    }
    if (deep) {
        for (const node_t *k = n->first; k != NULL; k = k->next) {
            node_t *kc = clone(d, k, 1);
            if (kc == NULL) {
                break;
            }
            kc->parent = c;
            if (c->last != NULL) {
                c->last->next = kc;
            } else {
                c->first = kc;
            }
            c->last = kc;
        }
    }
    return c;
}

/* -- attributes -------------------------------------------------------------------------------------- */

static void set_attr(dom_t *d, node_t *n, const char *name, const char *value, size_t vlen)
{
    char lname[64];
    size_t k = 0;
    for (; name[k] != '\0' && k < sizeof(lname) - 1; k++) {
        lname[k] = name[k] >= 'A' && name[k] <= 'Z' ? (char)(name[k] + 32) : name[k];
    }
    lname[k] = '\0';
    char *v = dup_str(d, value, vlen);
    if (v == NULL) {
        return;
    }
    for (attr_t *a = n->attrs; a != NULL; a = a->next) {
        if (strcmp(a->name, lname) == 0) {
            if (strcmp(a->value, v) == 0) {
                return; /* the same: nothing to restyle */
            }
            a->value = v;
            changed(d);
            return;
        }
    }
    attr_t *a = arena_alloc(&d->page->arena, sizeof(attr_t));
    if (a == NULL) {
        return;
    }
    a->name  = dup_str(d, lname, k);
    a->value = v;
    attr_t **tail = &n->attrs;
    while (*tail != NULL) {
        tail = &(*tail)->next;
    }
    *tail = a;
    changed(d);
}

static void remove_attr(dom_t *d, node_t *n, const char *name)
{
    for (attr_t **pp = &n->attrs; *pp != NULL; pp = &(*pp)->next) {
        if (strcmp((*pp)->name, name) == 0) {
            *pp = (*pp)->next;
            changed(d);
            return;
        }
    }
}

/* -- text ------------------------------------------------------------------------------------------- */

typedef struct {
    char  *p;
    size_t n, cap;
} sbuf_t;

static void sb_put(sbuf_t *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + n + 1) {
            cap *= 2;
        }
        char *q = kmalloc(cap);
        if (q == NULL) {
            return;
        }
        if (b->p != NULL) {
            memcpy(q, b->p, b->n);
            kfree(b->p);
        }
        b->p   = q;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

static void sb_puts(sbuf_t *b, const char *s)
{
    sb_put(b, s, strlen(s));
}

static jsval sb_done(js_rt *rt, sbuf_t *b)
{
    const jsval v = js_string(rt, b->p != NULL ? b->p : "", b->n);
    kfree(b->p);
    return v;
}

static void text_of(const node_t *n, sbuf_t *b, int depth)
{
    if (depth > 200) {
        return;
    }
    for (const node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_TEXT) {
            if (!is_comment(c) && c->text != NULL) {
                sb_puts(b, c->text);
            }
        } else {
            text_of(c, b, depth + 1);
        }
    }
}

/* innerText: what is shown, roughly - no scripts or styles, a block on a line of its own. */
static void inner_text(const node_t *n, sbuf_t *b, int depth)
{
    if (depth > 200) {
        return;
    }
    for (const node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_TEXT) {
            if (is_comment(c) || c->text == NULL) {
                continue;
            }
            int sp = b->n > 0 && (b->p[b->n - 1] == ' ' || b->p[b->n - 1] == '\n');
            for (const char *t = c->text; *t != '\0'; t++) {
                const int ws = *t == ' ' || *t == '\n' || *t == '\t' || *t == '\r';
                if (ws) {
                    if (!sp && b->n > 0) {
                        sb_put(b, " ", 1);
                    }
                    sp = 1;
                } else {
                    sb_put(b, t, 1);
                    sp = 0;
                }
            }
            continue;
        }
        if (c->tag == TAG_SCRIPT || c->tag == TAG_STYLE || (c->style != NULL && c->style->display == D_NONE)) {
            continue;
        }
        if (c->tag == TAG_BR) {
            sb_put(b, "\n", 1);
            continue;
        }
        const int block = c->style != NULL && c->style->display != D_INLINE && c->style->display != D_INLINE_BLOCK;
        if (block && b->n > 0 && b->p[b->n - 1] != '\n') {
            sb_put(b, "\n", 1);
        }
        inner_text(c, b, depth + 1);
        if (block && b->n > 0 && b->p[b->n - 1] != '\n') {
            sb_put(b, "\n", 1);
        }
    }
}

static void escape_html(sbuf_t *b, const char *s, int attr)
{
    for (; *s != '\0'; s++) {
        switch (*s) {
        case '&': sb_puts(b, "&amp;"); break;
        case '<': sb_puts(b, attr ? "<" : "&lt;"); break;
        case '>': sb_puts(b, attr ? ">" : "&gt;"); break;
        case '"': sb_puts(b, attr ? "&quot;" : "\""); break;
        default: sb_put(b, s, 1); break;
        }
    }
}

static int is_void_tag(int t)
{
    return t == TAG_BR || t == TAG_HR || t == TAG_IMG || t == TAG_INPUT || t == TAG_META || t == TAG_LINK ||
           t == TAG_WBR || t == TAG_SOURCE || t == TAG_AREA || t == TAG_BASE || t == TAG_COL || t == TAG_EMBED;
}

static void serialize(const node_t *n, sbuf_t *b, int self, int depth)
{
    if (depth > 200) {
        return;
    }
    if (n->type == NODE_TEXT) {
        if (is_comment(n)) {
            sb_puts(b, "<!---->");
        } else if (n->parent != NULL && (n->parent->tag == TAG_SCRIPT || n->parent->tag == TAG_STYLE)) {
            sb_puts(b, n->text != NULL ? n->text : "");
        } else {
            escape_html(b, n->text != NULL ? n->text : "", 0);
        }
        return;
    }
    if (self && !is_fragment(n)) {
        sb_put(b, "<", 1);
        sb_puts(b, n->name);
        for (const attr_t *a = n->attrs; a != NULL; a = a->next) {
            sb_put(b, " ", 1);
            sb_puts(b, a->name);
            sb_puts(b, "=\"");
            escape_html(b, a->value, 1);
            sb_put(b, "\"", 1);
        }
        sb_put(b, ">", 1);
        if (is_void_tag(n->tag)) {
            return;
        }
    }
    for (const node_t *c = n->first; c != NULL; c = c->next) {
        serialize(c, b, 1, depth + 1);
    }
    if (self && !is_fragment(n)) {
        sb_puts(b, "</");
        sb_puts(b, n->name);
        sb_put(b, ">", 1);
    }
}

static void set_children_text(dom_t *d, node_t *n, const char *s, size_t len)
{
    while (n->first != NULL) {
        detach(n->first);
    }
    if (len > 0) {
        node_t *t = new_text(d, s, len);
        if (t != NULL) {
            t->parent = n;
            n->first = n->last = t;
        }
    }
    changed(d);
}

static void set_inner_html(dom_t *d, node_t *n, const char *s, size_t len)
{
    while (n->first != NULL) {
        detach(n->first);
    }
    if (n->tag == TAG_SCRIPT || n->tag == TAG_STYLE || n->tag == TAG_TEXTAREA) {
        set_children_text(d, n, s, len);
        return;
    }
    html_parse_fragment(&d->page->doc, n, s, len);
    changed(d);
}

/* -- selectors --------------------------------------------------------------------------------------- *
 *
 * Their own, fuller than css.c's (which draws only what it can match): a
 * list of complex selectors, each compound parts right to left with their
 * combinators, and pseudo-classes a script asks with - :checked,
 * :disabled, :nth-child(2n+1), :not(...), :is(...) and the rest. */

typedef struct sel_part {
    const char *tag;
    const char *id;
    const char *cls[8];
    int         ncls;
    struct {
        const char *name, *value;
        char        op;  /* 0 has, '=' '~' '^' '$' '*' '|' */
        int         icase;
    } attr[6];
    int nattr;
    struct {
        int         kind;
        int         a, b;  /* an+b */
        const char *arg;   /* :not, :is: a selector list */
    } pseudo[6];
    int  npseudo;
    char comb;             /* to the part on the left: ' ' '>' '+' '~' */
} sel_part;

enum { PS_FIRST, PS_LAST, PS_ONLY, PS_NTH, PS_NTH_LAST, PS_FIRST_TYPE, PS_LAST_TYPE, PS_NTH_TYPE, PS_ONLY_TYPE,
       PS_NOT, PS_IS, PS_CHECKED, PS_DISABLED, PS_ENABLED, PS_EMPTY, PS_ROOT, PS_LINK, PS_NEVER, PS_ALWAYS,
       PS_HAS, PS_SELECTED, PS_REQUIRED, PS_FOCUS };

typedef struct {
    char    *mem;   /* everything a parse allocated, as strings */
    size_t   used, cap;
    sel_part parts[16];
    int      nparts;
} sel_t;

static const char *sel_str(sel_t *s, const char *p, size_t n)
{
    if (s->used + n + 1 > s->cap) {
        return NULL;
    }
    char *d = s->mem + s->used;
    memcpy(d, p, n);
    d[n] = '\0';
    s->used += n + 1;
    return d;
}

static int ident_ch(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           (uint8_t)c >= 0x80 || c == '\\';
}

static const char *sel_ident(sel_t *s, const char **pp, const char *e, int fold)
{
    char        buf[128];
    size_t      n = 0;
    const char *p = *pp;
    while (p < e && ident_ch(*p) && n + 1 < sizeof(buf)) {
        if (*p == '\\' && p + 1 < e) {
            p++;
        }
        buf[n++] = fold && *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
        p++;
    }
    *pp = p;
    return n > 0 ? sel_str(s, buf, n) : NULL;
}

static void skip_ws(const char **pp, const char *e)
{
    while (*pp < e && (**pp == ' ' || **pp == '\t' || **pp == '\n' || **pp == '\r')) {
        (*pp)++;
    }
}

/* an+b: "odd", "even", "3", "2n+1", "-n+3". */
static int parse_nth(const char *p, const char *e, int *a, int *b)
{
    skip_ws(&p, e);
    if (e - p >= 3 && strncmp(p, "odd", 3) == 0) {
        *a = 2, *b = 1;
        return 1;
    }
    if (e - p >= 4 && strncmp(p, "even", 4) == 0) {
        *a = 2, *b = 0;
        return 1;
    }
    int sign = 1, v = 0, any = 0;
    if (p < e && (*p == '-' || *p == '+')) {
        sign = *p == '-' ? -1 : 1;
        p++;
    }
    while (p < e && *p >= '0' && *p <= '9') {
        v = v * 10 + (*p++ - '0');
        any = 1;
    }
    if (p < e && *p == 'n') {
        *a = sign * (any ? v : 1);
        p++;
        skip_ws(&p, e);
        int bs = 1, bv = 0;
        if (p < e && (*p == '+' || *p == '-')) {
            bs = *p == '-' ? -1 : 1;
            p++;
            skip_ws(&p, e);
            while (p < e && *p >= '0' && *p <= '9') {
                bv = bv * 10 + (*p++ - '0');
            }
        }
        *b = bs * bv;
        return 1;
    }
    if (!any) {
        return 0;
    }
    *a = 0, *b = sign * v;
    return 1;
}

/* The end of a parenthesised argument starting at p (after '('). */
static const char *paren_end(const char *p, const char *e)
{
    int depth = 1;
    while (p < e) {
        if (*p == '(') {
            depth++;
        } else if (*p == ')' && --depth == 0) {
            return p;
        }
        p++;
    }
    return NULL;
}

static int parse_compound(sel_t *s, const char **pp, const char *e, sel_part *pt)
{
    const char *p   = *pp;
    int         any = 0;
    while (p < e) {
        if (*p == '*') {
            p++, any = 1;
        } else if (*p == '#') {
            p++;
            pt->id = sel_ident(s, &p, e, 0);
            any    = 1;
        } else if (*p == '.') {
            p++;
            const char *c = sel_ident(s, &p, e, 0);
            if (c == NULL || pt->ncls >= 8) {
                return 0;
            }
            pt->cls[pt->ncls++] = c;
            any                 = 1;
        } else if (*p == '[') {
            p++;
            skip_ws(&p, e);
            if (pt->nattr >= 6) {
                return 0;
            }
            const char *name = sel_ident(s, &p, e, 1);
            skip_ws(&p, e);
            char        op = 0;
            const char *val = NULL;
            int         icase = 0;
            if (p < e && *p == '=') {
                op = '=', p++;
            } else if (p + 1 < e && p[1] == '=' && (*p == '~' || *p == '^' || *p == '$' || *p == '*' || *p == '|')) {
                op = *p, p += 2;
            }
            if (op != 0) {
                skip_ws(&p, e);
                if (p < e && (*p == '"' || *p == '\'')) {
                    const char q = *p++, *st = p;
                    while (p < e && *p != q) {
                        p++;
                    }
                    val = sel_str(s, st, (size_t)(p - st));
                    p += p < e;
                } else {
                    val = sel_ident(s, &p, e, 0);
                }
                skip_ws(&p, e);
                if (p < e && (*p == 'i' || *p == 'I')) {
                    icase = 1, p++;
                    skip_ws(&p, e);
                }
            }
            if (p >= e || *p != ']' || name == NULL) {
                return 0;
            }
            p++;
            pt->attr[pt->nattr].name  = name;
            pt->attr[pt->nattr].value = val != NULL ? val : "";
            pt->attr[pt->nattr].op    = op;
            pt->attr[pt->nattr].icase = icase;
            pt->nattr++;
            any = 1;
        } else if (*p == ':') {
            p++;
            if (p < e && *p == ':') {
                p++; /* ::before and the like: there is no such element to find */
                sel_ident(s, &p, e, 1);
                if (pt->npseudo < 6) {
                    pt->pseudo[pt->npseudo++].kind = PS_NEVER;
                }
                any = 1;
                continue;
            }
            const char *name = sel_ident(s, &p, e, 1);
            if (name == NULL || pt->npseudo >= 6) {
                return 0;
            }
            int         kind = -1, a = 0, b = 0;
            const char *arg  = NULL;
            if (p < e && *p == '(') {
                const char *end = paren_end(p + 1, e);
                if (end == NULL) {
                    return 0;
                }
                arg = sel_str(s, p + 1, (size_t)(end - p - 1));
                p   = end + 1;
            }
            static const struct {
                const char *n;
                int         k;
            } names[] = { { "first-child", PS_FIRST }, { "last-child", PS_LAST }, { "only-child", PS_ONLY },
                          { "nth-child", PS_NTH }, { "nth-last-child", PS_NTH_LAST }, { "first-of-type", PS_FIRST_TYPE },
                          { "last-of-type", PS_LAST_TYPE }, { "nth-of-type", PS_NTH_TYPE }, { "only-of-type", PS_ONLY_TYPE },
                          { "not", PS_NOT }, { "is", PS_IS }, { "where", PS_IS }, { "matches", PS_IS }, { "has", PS_HAS },
                          { "checked", PS_CHECKED }, { "disabled", PS_DISABLED }, { "enabled", PS_ENABLED },
                          { "empty", PS_EMPTY }, { "root", PS_ROOT }, { "link", PS_LINK }, { "any-link", PS_LINK },
                          { "scope", PS_ALWAYS }, { "selected", PS_SELECTED }, { "required", PS_REQUIRED },
                          { "focus", PS_FOCUS }, { "focus-within", PS_NEVER }, { "focus-visible", PS_NEVER },
                          { "hover", PS_NEVER }, { "active", PS_NEVER }, { "visited", PS_NEVER }, { "target", PS_NEVER },
                          { "defined", PS_ALWAYS } };
            for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
                if (strcmp(names[i].n, name) == 0) {
                    kind = names[i].k;
                }
            }
            if (kind < 0) {
                kind = PS_NEVER; /* one we do not know matches nothing, as a browser that lacks it */
            }
            if ((kind == PS_NTH || kind == PS_NTH_LAST || kind == PS_NTH_TYPE) &&
                (arg == NULL || !parse_nth(arg, arg + strlen(arg), &a, &b))) {
                return 0;
            }
            pt->pseudo[pt->npseudo].kind = kind;
            pt->pseudo[pt->npseudo].a    = a;
            pt->pseudo[pt->npseudo].b    = b;
            pt->pseudo[pt->npseudo].arg  = arg;
            pt->npseudo++;
            any = 1;
        } else if (ident_ch(*p)) {
            pt->tag = sel_ident(s, &p, e, 1);
            any     = 1;
        } else {
            break;
        }
    }
    *pp = p;
    return any;
}

/* One complex selector, up to a ',' or the end. */
static int parse_complex(sel_t *s, const char **pp, const char *e)
{
    const char *p = *pp;
    s->nparts     = 0;
    char comb     = 0;
    skip_ws(&p, e);
    while (p < e && *p != ',') {
        if (*p == '>' || *p == '+' || *p == '~') {
            comb = *p++;
            skip_ws(&p, e);
            continue;
        }
        if (s->nparts == 16) {
            return 0;
        }
        sel_part *pt = &s->parts[s->nparts];
        memset(pt, 0, sizeof(*pt));
        pt->comb = s->nparts > 0 ? (comb != 0 ? comb : ' ') : 0;
        if (!parse_compound(s, &p, e, pt)) {
            return 0;
        }
        s->nparts++;
        comb = 0;
        const char *q = p;
        skip_ws(&p, e);
        if (p > q && comb == 0 && p < e && *p != ',' && *p != '>' && *p != '+' && *p != '~') {
            comb = ' ';
        }
    }
    *pp = p;
    return s->nparts > 0;
}

static int has_class_word(const char *v, const char *cls)
{
    const size_t cl = strlen(cls);
    for (const char *p = v; *p != '\0';) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f') {
            p++;
        }
        const char *w = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '\f') {
            p++;
        }
        if ((size_t)(p - w) == cl && cl > 0 && strncmp(w, cls, cl) == 0) {
            return 1;
        }
    }
    return 0;
}

static int lower_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        x = x >= 'A' && x <= 'Z' ? (char)(x + 32) : x;
        y = y >= 'A' && y <= 'Z' ? (char)(y + 32) : y;
        if (x != y) {
            return 0;
        }
    }
    return 1;
}

static int attr_match(const char *v, const char *want, char op, int icase)
{
    const size_t vl = strlen(v), wl = strlen(want);
    switch (op) {
    case 0: return 1;
    case '=': return vl == wl && (icase ? lower_eq(v, want, vl) : strcmp(v, want) == 0);
    case '~': return has_class_word(v, want);
    case '^': return wl > 0 && vl >= wl && (icase ? lower_eq(v, want, wl) : strncmp(v, want, wl) == 0);
    case '$': return wl > 0 && vl >= wl && (icase ? lower_eq(v + vl - wl, want, wl) : strcmp(v + vl - wl, want) == 0);
    case '*': return wl > 0 && strstr(v, want) != NULL;
    case '|': return strcmp(v, want) == 0 || (vl > wl && strncmp(v, want, wl) == 0 && v[wl] == '-');
    default: return 0;
    }
}

static int element_index(const node_t *n, int from_end, int same_type)
{
    int k = 0;
    if (n->parent == NULL) {
        return 1;
    }
    if (!from_end) {
        for (const node_t *c = n->parent->first; c != NULL && c != n; c = c->next) {
            if (c->type == NODE_ELEMENT && (!same_type || strcmp(c->name, n->name) == 0)) {
                k++;
            }
        }
        return k + 1;
    }
    int after = 0, seen = 0;
    for (const node_t *c = n->parent->first; c != NULL; c = c->next) {
        if (c == n) {
            seen = 1;
            continue;
        }
        if (seen && c->type == NODE_ELEMENT && (!same_type || strcmp(c->name, n->name) == 0)) {
            after++;
        }
    }
    return after + 1;
}

static int nth_ok(int a, int b, int i)
{
    if (a == 0) {
        return i == b;
    }
    const int d = i - b;
    return d % a == 0 && d / a >= 0;
}

static int matches_list(dom_t *d, const char *list, const node_t *n, int depth);

static int match_compound(dom_t *d, const sel_part *pt, const node_t *n, int depth)
{
    if (n->type != NODE_ELEMENT || is_fragment(n)) {
        return 0;
    }
    if (pt->tag != NULL && strcmp(pt->tag, n->name) != 0) {
        return 0;
    }
    if (pt->id != NULL) {
        const char *id = node_attr(n, "id");
        if (id == NULL || strcmp(id, pt->id) != 0) {
            return 0;
        }
    }
    if (pt->ncls > 0) {
        const char *c = node_attr(n, "class");
        if (c == NULL) {
            return 0;
        }
        for (int i = 0; i < pt->ncls; i++) {
            if (!has_class_word(c, pt->cls[i])) {
                return 0;
            }
        }
    }
    for (int i = 0; i < pt->nattr; i++) {
        const char *v = node_attr(n, pt->attr[i].name);
        if (v == NULL || !attr_match(v, pt->attr[i].value, pt->attr[i].op, pt->attr[i].icase)) {
            return 0;
        }
    }
    for (int i = 0; i < pt->npseudo; i++) {
        const int k = pt->pseudo[i].kind;
        int       ok;
        switch (k) {
        case PS_FIRST: ok = element_index(n, 0, 0) == 1; break;
        case PS_LAST: ok = element_index(n, 1, 0) == 1; break;
        case PS_ONLY: ok = element_index(n, 0, 0) == 1 && element_index(n, 1, 0) == 1; break;
        case PS_NTH: ok = nth_ok(pt->pseudo[i].a, pt->pseudo[i].b, element_index(n, 0, 0)); break;
        case PS_NTH_LAST: ok = nth_ok(pt->pseudo[i].a, pt->pseudo[i].b, element_index(n, 1, 0)); break;
        case PS_FIRST_TYPE: ok = element_index(n, 0, 1) == 1; break;
        case PS_LAST_TYPE: ok = element_index(n, 1, 1) == 1; break;
        case PS_NTH_TYPE: ok = nth_ok(pt->pseudo[i].a, pt->pseudo[i].b, element_index(n, 0, 1)); break;
        case PS_ONLY_TYPE: ok = element_index(n, 0, 1) == 1 && element_index(n, 1, 1) == 1; break;
        case PS_NOT: ok = pt->pseudo[i].arg != NULL && !matches_list(d, pt->pseudo[i].arg, n, depth + 1); break;
        case PS_IS: ok = pt->pseudo[i].arg != NULL && matches_list(d, pt->pseudo[i].arg, n, depth + 1); break;
        case PS_HAS: {
            ok = 0;
            /* Any descendant matching: enough for :has(> x) and :has(x) alike, roughly. */
            const char *arg = pt->pseudo[i].arg;
            while (arg != NULL && (*arg == '>' || *arg == ' ')) {
                arg++;
            }
            for (const node_t *c = n->first; c != NULL && !ok && arg != NULL; c = c->next) {
                if (c->type == NODE_ELEMENT) {
                    ok = matches_list(d, arg, c, depth + 1);
                }
            }
            break;
        }
        case PS_CHECKED: {
            const char *t = node_attr(n, "type");
            const int   box = n->tag == TAG_INPUT && t != NULL && (strcmp(t, "checkbox") == 0 || strcmp(t, "radio") == 0);
            ok = box ? (n->value != NULL ? n->checked : node_attr(n, "checked") != NULL)
                     : n->tag == TAG_OPTION && (n->checked || node_attr(n, "selected") != NULL);
            break;
        }
        case PS_SELECTED: ok = n->tag == TAG_OPTION && (n->checked || node_attr(n, "selected") != NULL); break;
        case PS_DISABLED: ok = node_attr(n, "disabled") != NULL; break;
        case PS_ENABLED:
            ok = (n->tag == TAG_INPUT || n->tag == TAG_BUTTON || n->tag == TAG_SELECT || n->tag == TAG_TEXTAREA) &&
                 node_attr(n, "disabled") == NULL;
            break;
        case PS_REQUIRED: ok = node_attr(n, "required") != NULL; break;
        case PS_EMPTY: {
            ok = 1;
            for (const node_t *c = n->first; c != NULL && ok; c = c->next) {
                ok = c->type == NODE_TEXT && (c->text == NULL || c->text[0] == '\0' || is_comment(c));
            }
            break;
        }
        case PS_ROOT: ok = n == d->page->doc.root; break;
        case PS_LINK: ok = n->tag == TAG_A && node_attr(n, "href") != NULL; break;
        case PS_FOCUS: ok = n == d->page->focus; break;
        case PS_ALWAYS: ok = 1; break;
        default: ok = 0; break;
        }
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

static int match_from(dom_t *d, const sel_t *s, int i, const node_t *n, const node_t *scope, int budget)
{
    if (!match_compound(d, &s->parts[i], n, 0)) {
        return 0;
    }
    if (i == 0) {
        return 1;
    }
    if (budget <= 0) {
        return 0;
    }
    switch (s->parts[i].comb) {
    case '>': return n->parent != NULL && n->parent != scope && match_from(d, s, i - 1, n->parent, scope, budget - 1);
    case '+': {
        const node_t *prev = NULL;
        for (const node_t *c = n->parent != NULL ? n->parent->first : NULL; c != NULL && c != n; c = c->next) {
            if (c->type == NODE_ELEMENT) {
                prev = c;
            }
        }
        return prev != NULL && match_from(d, s, i - 1, prev, scope, budget - 1);
    }
    case '~':
        for (const node_t *c = n->parent != NULL ? n->parent->first : NULL; c != NULL && c != n; c = c->next) {
            if (c->type == NODE_ELEMENT && match_from(d, s, i - 1, c, scope, budget - 1)) {
                return 1;
            }
        }
        return 0;
    default:
        for (const node_t *a = n->parent; a != NULL && a != scope; a = a->parent) {
            if (match_from(d, s, i - 1, a, scope, budget - 1)) {
                return 1;
            }
        }
        return 0;
    }
}

static sel_t *sel_new(void)
{
    sel_t *s = kzalloc(sizeof(sel_t));
    if (s == NULL) {
        return NULL;
    }
    s->cap = 4096;
    s->mem = kmalloc(s->cap);
    if (s->mem == NULL) {
        kfree(s);
        return NULL;
    }
    return s;
}

static void sel_free(sel_t *s)
{
    if (s != NULL) {
        kfree(s->mem);
        kfree(s);
    }
}

static int matches_list(dom_t *d, const char *list, const node_t *n, int depth)
{
    if (depth > 8) {
        return 0;
    }
    sel_t *s = sel_new();
    if (s == NULL) {
        return 0;
    }
    const char *p = list, *e = list + strlen(list);
    int         hit = 0;
    while (p < e && !hit) {
        s->used = 0;
        if (!parse_complex(s, &p, e)) {
            break;
        }
        hit = match_from(d, s, s->nparts - 1, n, NULL, 64);
        if (p < e && *p == ',') {
            p++;
        }
    }
    sel_free(s);
    return hit;
}

/* Every element under root (not root itself) the list matches, in order, up to max: into out. */
typedef struct {
    node_t **v;
    uint32_t n, cap;
} nodes_t;

static void nodes_add(nodes_t *l, node_t *n)
{
    if (l->n == l->cap) {
        const uint32_t cap = l->cap ? l->cap * 2 : 32;
        node_t       **v   = kmalloc(sizeof(node_t *) * cap);
        if (v == NULL) {
            return;
        }
        if (l->v != NULL) {
            memcpy(v, l->v, sizeof(node_t *) * l->n);
            kfree(l->v);
        }
        l->v   = v;
        l->cap = cap;
    }
    l->v[l->n++] = n;
}

static int select_all(dom_t *d, node_t *root, const char *list, size_t len, nodes_t *out, uint32_t max)
{
    /* The selectors parsed once, then each element tried against each. */
    sel_t *sels[16];
    int    ns = 0;
    char  *copy = kmalloc(len + 1);
    if (copy == NULL) {
        return -1;
    }
    memcpy(copy, list, len);
    copy[len] = '\0';
    const char *p = copy, *e = copy + len;
    int         bad = 0;
    while (p < e && ns < 16) {
        sel_t *s = sel_new();
        if (s == NULL) {
            bad = 1;
            break;
        }
        if (!parse_complex(s, &p, e)) {
            sel_free(s);
            bad = 1;
            break;
        }
        sels[ns++] = s;
        skip_ws(&p, e);
        if (p < e && *p == ',') {
            p++;
        } else if (p < e) {
            bad = 1;
            break;
        }
    }
    if (!bad && ns > 0) {
        /* Depth first, in document order, without recursion. */
        node_t *n = root->first;
        while (n != NULL && out->n < max) {
            if (n->type == NODE_ELEMENT) {
                for (int i = 0; i < ns; i++) {
                    if (match_from(d, sels[i], sels[i]->nparts - 1, n, NULL, 64)) {
                        nodes_add(out, n);
                        break;
                    }
                }
            }
            if (n->first != NULL) {
                n = n->first;
                continue;
            }
            while (n != NULL && n != root && n->next == NULL) {
                n = n->parent;
            }
            if (n == NULL || n == root) {
                break;
            }
            n = n->next;
        }
    }
    for (int i = 0; i < ns; i++) {
        sel_free(sels[i]);
    }
    kfree(copy);
    return bad || ns == 0 ? -1 : 0;
}

/* -- lists ----------------------------------------------------------------------------------------- */

static jsval node_list(dom_t *d, nodes_t *l)
{
    js_rt      *rt  = d->rt;
    const jsval arr = js_new_array(rt, 0);
    int         h   = js_root(rt, arr);
    for (uint32_t i = 0; i < l->n; i++) {
        js_set_index(rt, arr, i, wrap(d, l->v[i]));
    }
    js_unroot(rt, h);
    kfree(l->v);
    /* A NodeList: an array, with item(). */
    if (js_is_object(d->proto_list)) {
        js_set(rt, arr, "__proto__", d->proto_list);
    }
    return arr;
}

static void walk(node_t *root, int (*want)(node_t *, const void *), const void *cx, nodes_t *out)
{
    node_t *n = root->first;
    while (n != NULL) {
        if (n->type == NODE_ELEMENT && want(n, cx)) {
            nodes_add(out, n);
        }
        if (n->first != NULL) {
            n = n->first;
            continue;
        }
        while (n != NULL && n != root && n->next == NULL) {
            n = n->parent;
        }
        if (n == NULL || n == root) {
            break;
        }
        n = n->next;
    }
}

static int want_tag(node_t *n, const void *cx)
{
    const char *t = cx;
    return (t[0] == '*' && t[1] == '\0') || strcmp(n->name, t) == 0;
}

static int want_class(node_t *n, const void *cx)
{
    const char *c = node_attr(n, "class");
    if (c == NULL) {
        return 0;
    }
    /* Every class listed. */
    const char *w = cx;
    char        one[128];
    for (const char *p = w; *p != '\0';) {
        while (*p == ' ') {
            p++;
        }
        size_t k = 0;
        while (*p != '\0' && *p != ' ' && k < sizeof(one) - 1) {
            one[k++] = *p++;
        }
        one[k] = '\0';
        if (k > 0 && !has_class_word(c, one)) {
            return 0;
        }
    }
    return 1;
}

static int want_name(node_t *n, const void *cx)
{
    const char *v = node_attr(n, "name");
    return v != NULL && strcmp(v, cx) == 0;
}

static node_t *find_id(dom_t *d, node_t *root, const char *id)
{
    (void)d;
    node_t *n = root;
    while (n != NULL) {
        if (n->type == NODE_ELEMENT) {
            const char *v = node_attr(n, "id");
            if (v != NULL && strcmp(v, id) == 0) {
                return n;
            }
        }
        if (n->first != NULL) {
            n = n->first;
            continue;
        }
        while (n != NULL && n != root && n->next == NULL) {
            n = n->parent;
        }
        if (n == NULL || n == root) {
            break;
        }
        n = n->next;
    }
    return NULL;
}

/* -- where things are ---------------------------------------------------------------------------------- */

static void render(dom_t *d);

/* The layout up to date, for a question about it. */
static void fresh_layout(dom_t *d)
{
    if (d->dirty) {
        render(d);
    }
}

/* n's box: a block's from layout, else the union of what was drawn for n and below. */
static int box_of(dom_t *d, node_t *n, int *x, int *y, int *w, int *h)
{
    page_t *p = d->page;
    fresh_layout(d);
    if (n->type == NODE_ELEMENT && n->bgen == p->layout_gen && n->bw > 0) {
        *x = n->bx, *y = n->by, *w = n->bw, *h = n->bh;
        return 1;
    }
    int found = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (int i = 0; i < p->nitems; i++) {
        const item_t *it = &p->items[i];
        if (it->node == NULL || !contains(n, it->node)) {
            continue;
        }
        if (!found) {
            x0 = it->x, y0 = it->y, x1 = it->x + it->w, y1 = it->y + it->h;
            found = 1;
        } else {
            x0 = it->x < x0 ? it->x : x0;
            y0 = it->y < y0 ? it->y : y0;
            x1 = it->x + it->w > x1 ? it->x + it->w : x1;
            y1 = it->y + it->h > y1 ? it->y + it->h : y1;
        }
    }
    *x = x0, *y = y0, *w = x1 - x0, *h = y1 - y0;
    return found;
}

/* -- Node -------------------------------------------------------------------------------------------- */

enum { N_TYPE, N_NAME, N_VALUE, N_TEXT, N_PARENT, N_PARENT_EL, N_CHILDREN_ALL, N_FIRST, N_LAST, N_NEXT, N_PREV,
       N_OWNER, N_CONNECTED };

static int connected(dom_t *d, const node_t *n)
{
    while (n->parent != NULL) {
        n = n->parent;
    }
    return n == d->page->doc.root;
}

NATIVE(node_get)
{
    (void)argc, (void)argv;
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    switch (magic) {
    case N_TYPE: return js_number(n->type == NODE_TEXT ? (is_comment(n) ? 8 : 3) : is_fragment(n) ? 11 : 1);
    case N_NAME: {
        if (n->type == NODE_TEXT) {
            return js_cstring(rt, is_comment(n) ? "#comment" : "#text");
        }
        if (is_fragment(n)) {
            return js_cstring(rt, "#document-fragment");
        }
        char up[64];
        size_t k = 0;
        for (; n->name[k] != '\0' && k < sizeof(up) - 1; k++) {
            up[k] = n->name[k] >= 'a' && n->name[k] <= 'z' ? (char)(n->name[k] - 32) : n->name[k];
        }
        up[k] = '\0';
        return js_cstring(rt, up);
    }
    case N_VALUE: return n->type == NODE_TEXT ? js_cstring(rt, n->text != NULL ? n->text : "") : JS_NULL;
    case N_TEXT: {
        if (n->type == NODE_TEXT) {
            return js_cstring(rt, n->text != NULL ? n->text : "");
        }
        sbuf_t b = { 0 };
        text_of(n, &b, 0);
        return sb_done(rt, &b);
    }
    case N_PARENT: return n->parent != NULL ? wrap(d, n->parent) : (n == d->page->doc.root ? d->document : JS_NULL);
    case N_PARENT_EL: return n->parent != NULL && !is_fragment(n->parent) ? wrap(d, n->parent) : JS_NULL;
    case N_CHILDREN_ALL: {
        nodes_t l = { 0 };
        for (node_t *c = n->first; c != NULL; c = c->next) {
            nodes_add(&l, c);
        }
        return node_list(d, &l);
    }
    case N_FIRST: return wrap(d, n->first);
    case N_LAST: return wrap(d, n->last);
    case N_NEXT: return wrap(d, n->next);
    case N_PREV: {
        node_t *prev = NULL;
        for (node_t *c = n->parent != NULL ? n->parent->first : NULL; c != NULL && c != n; c = c->next) {
            prev = c;
        }
        return wrap(d, prev);
    }
    case N_OWNER: return d->document;
    default: return js_bool(connected(d, n));
    }
}

NATIVE(node_set)
{
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    const jsval v = js_to_string(rt, ARG(0));
    if (v == JS_EXCEPTION) {
        return v;
    }
    size_t      len;
    const char *s = js_string_bytes(rt, v, &len);
    if (n->type == NODE_TEXT) {
        n->text = dup_str(d, s, len);
        changed(d);
    } else if (magic == N_TEXT) {
        set_children_text(d, n, s, len);
    }
    return JS_UNDEFINED;
}

/* appendChild (0), removeChild (1), insertBefore (2), replaceChild (3), contains (4), cloneNode (5), hasChildNodes (6). */
NATIVE(node_op)
{
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    node_t *a = arg_node(ARG(0));
    switch (magic) {
    case 0:
        if (a == NULL) {
            return js_throw_type(rt, "Failed to execute 'appendChild' on 'Node': parameter 1 is not of type 'Node'.");
        }
        return insert(d, n, a, NULL) < 0 ? JS_EXCEPTION : ARG(0);
    case 1:
        if (a == NULL || a->parent != n) {
            return js_throw(rt, js_new_error(rt, "Error", "NotFoundError: The node to be removed is not a child of this node."));
        }
        detach(a);
        changed(d);
        return ARG(0);
    case 2: {
        if (a == NULL) {
            return js_throw_type(rt, "Failed to execute 'insertBefore' on 'Node': parameter 1 is not of type 'Node'.");
        }
        node_t *ref = arg_node(ARG(1));
        if (ref != NULL && ref->parent != n) {
            return js_throw(rt, js_new_error(rt, "Error", "NotFoundError: The node before which the new node is to be inserted is not a child of this node."));
        }
        return insert(d, n, a, ref) < 0 ? JS_EXCEPTION : ARG(0);
    }
    case 3: {
        node_t *old = arg_node(ARG(1));
        if (a == NULL || old == NULL || old->parent != n) {
            return js_throw(rt, js_new_error(rt, "Error", "NotFoundError: The node to be replaced is not a child of this node."));
        }
        if (a != old) {
            node_t *after = old->next;
            detach(old);
            if (insert(d, n, a, after) < 0) {
                return JS_EXCEPTION;
            }
        }
        changed(d);
        return ARG(1);
    }
    case 4: return js_bool(a != NULL && contains(n, a));
    case 5: {
        node_t *c = clone(d, n, js_truthy(ARG(0)));
        return c != NULL ? wrap(d, c) : JS_NULL;
    }
    default: return js_bool(n->first != NULL);
    }
}

/* -- Element ------------------------------------------------------------------------------------------- */

enum { E_TAG, E_ID, E_CLASS, E_INNER, E_OUTER, E_INNERTEXT, E_CHILDREN, E_FIRST_EL, E_LAST_EL, E_NEXT_EL, E_PREV_EL,
       E_COUNT, E_VALUE, E_CHECKED, E_SEL_INDEX, E_OFFSET_W, E_OFFSET_H, E_OFFSET_L, E_OFFSET_T, E_CLIENT_W,
       E_CLIENT_H, E_SCROLL_W, E_SCROLL_H, E_SCROLL_T, E_SCROLL_L, E_ATTRS, E_DEFAULT_VALUE };

static char *field_buf(dom_t *d, node_t *n)
{
    /* As the browser keeps a field's value: 512 bytes in the page's arena (app_web.c's field_value). */
    if (n->value == NULL) {
        n->value = arena_alloc(&d->page->arena, 512);
        if (n->value != NULL) {
            const char *v = node_attr(n, "value");
            if (n->tag == TAG_TEXTAREA && n->first != NULL && n->first->text != NULL) {
                v = n->first->text;
            }
            ksnprintf(n->value, 512, "%s", v != NULL ? v : "");
            n->checked = node_attr(n, "checked") != NULL;
        }
    }
    return n->value;
}

static node_t *chosen_option(node_t *sel, int *index)
{
    node_t *chosen = NULL;
    int     i = 0, at = -1;
    for (node_t *op = sel->first; op != NULL; op = op->next) {
        /* Options in optgroups too. */
        if (op->tag == TAG_OPTGROUP) {
            for (node_t *g = op->first; g != NULL; g = g->next) {
                if (g->tag == TAG_OPTION) {
                    if (chosen == NULL || node_attr(g, "selected") != NULL || g->checked) {
                        chosen = g, at = i;
                    }
                    i++;
                }
            }
            continue;
        }
        if (op->tag == TAG_OPTION) {
            if (chosen == NULL || node_attr(op, "selected") != NULL || op->checked) {
                chosen = op, at = i;
            }
            i++;
        }
    }
    if (index != NULL) {
        *index = at;
    }
    return chosen;
}

static void option_text(node_t *op, sbuf_t *b)
{
    text_of(op, b, 0);
}

NATIVE(el_get)
{
    (void)argc, (void)argv;
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    if (n->type != NODE_ELEMENT) {
        return JS_UNDEFINED;
    }
    switch (magic) {
    case E_TAG: {
        char up[64];
        size_t k = 0;
        for (; n->name[k] != '\0' && k < sizeof(up) - 1; k++) {
            up[k] = n->name[k] >= 'a' && n->name[k] <= 'z' ? (char)(n->name[k] - 32) : n->name[k];
        }
        up[k] = '\0';
        return js_cstring(rt, up);
    }
    case E_ID: {
        const char *v = node_attr(n, "id");
        return js_cstring(rt, v != NULL ? v : "");
    }
    case E_CLASS: {
        const char *v = node_attr(n, "class");
        return js_cstring(rt, v != NULL ? v : "");
    }
    case E_INNER: case E_OUTER: {
        sbuf_t b = { 0 };
        serialize(n, &b, magic == E_OUTER, 0);
        return sb_done(rt, &b);
    }
    case E_INNERTEXT: {
        fresh_layout(d);
        sbuf_t b = { 0 };
        inner_text(n, &b, 0);
        while (b.n > 0 && (b.p[b.n - 1] == '\n' || b.p[b.n - 1] == ' ')) {
            b.p[--b.n] = '\0';
        }
        return sb_done(rt, &b);
    }
    case E_CHILDREN: {
        nodes_t l = { 0 };
        for (node_t *c = n->first; c != NULL; c = c->next) {
            if (c->type == NODE_ELEMENT) {
                nodes_add(&l, c);
            }
        }
        return node_list(d, &l);
    }
    case E_FIRST_EL: case E_LAST_EL: {
        node_t *hit = NULL;
        for (node_t *c = n->first; c != NULL; c = c->next) {
            if (c->type == NODE_ELEMENT) {
                hit = c;
                if (magic == E_FIRST_EL) {
                    break;
                }
            }
        }
        return wrap(d, hit);
    }
    case E_NEXT_EL: {
        for (node_t *c = n->next; c != NULL; c = c->next) {
            if (c->type == NODE_ELEMENT) {
                return wrap(d, c);
            }
        }
        return JS_NULL;
    }
    case E_PREV_EL: {
        node_t *prev = NULL;
        for (node_t *c = n->parent != NULL ? n->parent->first : NULL; c != NULL && c != n; c = c->next) {
            if (c->type == NODE_ELEMENT) {
                prev = c;
            }
        }
        return wrap(d, prev);
    }
    case E_COUNT: {
        int k = 0;
        for (node_t *c = n->first; c != NULL; c = c->next) {
            k += c->type == NODE_ELEMENT;
        }
        return js_number(k);
    }
    case E_VALUE: {
        if (n->tag == TAG_SELECT) {
            node_t *op = chosen_option(n, NULL);
            if (op == NULL) {
                return js_cstring(rt, "");
            }
            const char *v = node_attr(op, "value");
            if (v != NULL) {
                return js_cstring(rt, v);
            }
            sbuf_t b = { 0 };
            option_text(op, &b);
            return sb_done(rt, &b);
        }
        if (n->tag == TAG_OPTION) {
            const char *v = node_attr(n, "value");
            if (v != NULL) {
                return js_cstring(rt, v);
            }
            sbuf_t b = { 0 };
            option_text(n, &b);
            return sb_done(rt, &b);
        }
        if (n->tag == TAG_INPUT || n->tag == TAG_TEXTAREA) {
            const char *t = node_attr(n, "type");
            if (n->tag == TAG_INPUT && t != NULL && (strcmp(t, "checkbox") == 0 || strcmp(t, "radio") == 0)) {
                const char *v = node_attr(n, "value");
                return js_cstring(rt, v != NULL ? v : "on");
            }
            if (n->value != NULL) {
                return js_cstring(rt, n->value);
            }
            const char *v = n->tag == TAG_TEXTAREA && n->first != NULL ? n->first->text : node_attr(n, "value");
            return js_cstring(rt, v != NULL ? v : "");
        }
        const char *v = node_attr(n, "value");
        return v != NULL ? js_cstring(rt, v) : (n->tag == TAG_BUTTON ? js_cstring(rt, "") : JS_UNDEFINED);
    }
    case E_DEFAULT_VALUE: {
        const char *v = node_attr(n, "value");
        return js_cstring(rt, v != NULL ? v : "");
    }
    case E_CHECKED:
        if (n->tag == TAG_OPTION) {
            return js_bool(n->checked || node_attr(n, "selected") != NULL);
        }
        return js_bool(n->value != NULL ? n->checked : node_attr(n, "checked") != NULL);
    case E_SEL_INDEX: {
        int at;
        chosen_option(n, &at);
        return js_number(at);
    }
    case E_ATTRS: {
        const jsval arr = js_new_array(rt, 0);
        int         h   = js_root(rt, arr);
        uint32_t    i   = 0;
        for (const attr_t *a = n->attrs; a != NULL; a = a->next) {
            const jsval o = js_new_object(rt);
            js_set_index(rt, arr, i++, o);
            js_set(rt, o, "name", js_cstring(rt, a->name));
            js_set(rt, o, "value", js_cstring(rt, a->value));
            js_set(rt, o, "nodeName", js_cstring(rt, a->name));
            js_set(rt, o, "nodeValue", js_cstring(rt, a->value));
        }
        js_unroot(rt, h);
        return arr;
    }
    default: {
        int x, y, w, h;
        const int ok = box_of(d, n, &x, &y, &w, &h);
        switch (magic) {
        case E_OFFSET_W: case E_CLIENT_W: case E_SCROLL_W: return js_number(ok ? w : 0);
        case E_OFFSET_H: case E_CLIENT_H: case E_SCROLL_H: return js_number(ok ? h : 0);
        case E_OFFSET_L: return js_number(ok ? x : 0);
        case E_OFFSET_T: return js_number(ok ? y : 0);
        case E_SCROLL_T:
            return js_number(n == d->page->doc.root || n->tag == TAG_BODY ? d->s->scroll_y : 0);
        default: return js_number(0);
        }
    }
    }
}

NATIVE(el_set)
{
    (void)argc;
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    if (n->type != NODE_ELEMENT) {
        return JS_UNDEFINED;
    }
    if (magic == E_CHECKED) {
        field_buf(d, n);
        if (n->tag == TAG_OPTION) {
            n->checked = js_truthy(ARG(0));
        } else {
            n->checked = js_truthy(ARG(0));
            /* A radio checked: the others of its group not. */
            const char *t = node_attr(n, "type"), *name = node_attr(n, "name");
            if (n->checked && t != NULL && strcmp(t, "radio") == 0 && name != NULL) {
                node_t *form = n;
                while (form->parent != NULL && form->tag != TAG_FORM) {
                    form = form->parent;
                }
                nodes_t l = { 0 };
                walk(form, want_name, name, &l);
                for (uint32_t i = 0; i < l.n; i++) {
                    if (l.v[i] != n && l.v[i]->tag == TAG_INPUT) {
                        field_buf(d, l.v[i]);
                        l.v[i]->checked = 0;
                    }
                }
                kfree(l.v);
            }
        }
        d->dirty = 1;
        return JS_UNDEFINED;
    }
    if (magic == E_SEL_INDEX) {
        int32_t want;
        if (js_to_int32(rt, ARG(0), &want) < 0) {
            return JS_EXCEPTION;
        }
        int i = 0;
        for (node_t *op = n->first; op != NULL; op = op->next) {
            if (op->tag != TAG_OPTION) {
                continue;
            }
            op->checked = i == want;
            remove_attr(d, op, "selected");
            i++;
        }
        d->dirty = 1;
        return JS_UNDEFINED;
    }
    if (magic == E_SCROLL_T) {
        double y;
        if (js_to_number(rt, ARG(0), &y) < 0) {
            return JS_EXCEPTION;
        }
        if (n == d->page->doc.root || n->tag == TAG_BODY) {
            web_req_t r;
            memset(&r, 0, sizeof(r));
            r.type = WREQ_SCROLL;
            r.y    = y != y ? 0 : (int)y;
            script_request(d->s, &r);
        }
        return JS_UNDEFINED;
    }
    const jsval v = js_to_string(rt, ARG(0));
    if (v == JS_EXCEPTION) {
        return v;
    }
    size_t      len;
    const char *s = js_string_bytes(rt, v, &len);
    switch (magic) {
    case E_ID: set_attr(d, n, "id", s, len); break;
    case E_CLASS: set_attr(d, n, "class", s, len); break;
    case E_INNER: set_inner_html(d, n, s, len); break;
    case E_OUTER: {
        node_t *parent = n->parent;
        if (parent == NULL) {
            break;
        }
        node_t *holder = new_element(d, "div", 3);
        if (holder == NULL) {
            break;
        }
        html_parse_fragment(&d->page->doc, holder, s, len);
        node_t *after = n->next;
        detach(n);
        while (holder->first != NULL) {
            node_t *c = holder->first;
            detach(c);
            insert(d, parent, c, after);
        }
        changed(d);
        break;
    }
    case E_INNERTEXT: set_children_text(d, n, s, len); break;
    case E_VALUE:
        if (n->tag == TAG_SELECT) {
            for (node_t *op = n->first; op != NULL; op = op->next) {
                if (op->tag != TAG_OPTION) {
                    continue;
                }
                const char *ov = node_attr(op, "value");
                sbuf_t      b  = { 0 };
                if (ov == NULL) {
                    option_text(op, &b);
                    ov = b.p != NULL ? b.p : "";
                }
                op->checked = strlen(ov) == len && memcmp(ov, s, len) == 0;
                remove_attr(d, op, "selected");
                kfree(b.p);
            }
        } else if (n->tag == TAG_INPUT || n->tag == TAG_TEXTAREA) {
            char *buf = field_buf(d, n);
            if (buf != NULL) {
                const size_t k = len < 511 ? len : 511;
                memcpy(buf, s, k);
                buf[k] = '\0';
            }
        } else {
            set_attr(d, n, "value", s, len);
        }
        d->dirty = 1;
        break;
    case E_DEFAULT_VALUE: set_attr(d, n, "value", s, len); break;
    default: break;
    }
    return JS_UNDEFINED;
}

/* getAttribute (0), setAttribute (1), removeAttribute (2), hasAttribute (3), toggleAttribute (4), getAttributeNames (5). */
NATIVE(el_attr)
{
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    if (n->type != NODE_ELEMENT) {
        return JS_UNDEFINED;
    }
    if (magic == 5) {
        const jsval arr = js_new_array(rt, 0);
        uint32_t    i   = 0;
        for (const attr_t *a = n->attrs; a != NULL; a = a->next) {
            js_set_index(rt, arr, i++, js_cstring(rt, a->name));
        }
        return arr;
    }
    char name[128];
    if (js_to_cstr(rt, ARG(0), name, sizeof(name)) < 0) {
        return JS_EXCEPTION;
    }
    for (char *c = name; *c != '\0'; c++) {
        *c = *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;
    }
    switch (magic) {
    case 0: {
        const char *v = node_attr(n, name);
        return v != NULL ? js_cstring(rt, v) : JS_NULL;
    }
    case 1: {
        const jsval v = js_to_string(rt, ARG(1));
        if (v == JS_EXCEPTION) {
            return v;
        }
        size_t      len;
        const char *s = js_string_bytes(rt, v, &len);
        set_attr(d, n, name, s, len);
        if (n->tag == TAG_SCRIPT && strcmp(name, "src") == 0) {
            run_inserted_scripts(d, n);
        }
        return JS_UNDEFINED;
    }
    case 2: remove_attr(d, n, name); return JS_UNDEFINED;
    case 3: return js_bool(node_attr(n, name) != NULL);
    default: {
        const int has  = node_attr(n, name) != NULL;
        const int want = argc > 1 ? js_truthy(argv[1]) : !has;
        if (want && !has) {
            set_attr(d, n, name, "", 0);
        } else if (!want && has) {
            remove_attr(d, n, name);
        }
        return js_bool(want);
    }
    }
}

/* querySelector (0), querySelectorAll (1), matches (2), closest (3),
 * getElementsByTagName (4), getElementsByClassName (5), getElementsByName (6). */
static jsval query(dom_t *d, node_t *n, int argc, jsval *argv, int magic)
{
    js_rt      *rt = d->rt;
    const jsval sv = js_to_string(rt, ARG(0));
    if (sv == JS_EXCEPTION) {
        return sv;
    }
    size_t      len;
    const char *s = js_string_bytes(rt, sv, &len);
    if (magic >= 4) {
        char key[200];
        js_to_cstr(rt, sv, key, sizeof(key));
        if (magic == 4) {
            for (char *c = key; *c != '\0'; c++) {
                *c = *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;
            }
        }
        nodes_t l = { 0 };
        walk(n, magic == 4 ? want_tag : magic == 5 ? want_class : want_name, key, &l);
        return node_list(d, &l);
    }
    if (magic == 2 || magic == 3) {
        char *copy = kmalloc(len + 1);
        if (copy == NULL) {
            return JS_NULL;
        }
        memcpy(copy, s, len);
        copy[len] = '\0';
        for (node_t *a = n; a != NULL; a = magic == 3 ? a->parent : NULL) {
            if (a->type == NODE_ELEMENT && matches_list(d, copy, a, 0)) {
                kfree(copy);
                return magic == 2 ? JS_TRUE : wrap(d, a);
            }
            if (magic == 2) {
                break;
            }
        }
        kfree(copy);
        return magic == 2 ? JS_FALSE : JS_NULL;
    }
    nodes_t l = { 0 };
    if (select_all(d, n, s, len, &l, magic == 0 ? 1 : 0x7FFFFFFF) < 0) {
        kfree(l.v);
        char msg[300];
        ksnprintf(msg, sizeof(msg), "SyntaxError: '%.*s' is not a valid selector", (int)(len < 200 ? len : 200), s);
        return js_throw(rt, js_new_error(rt, "SyntaxError", msg + 13));
    }
    if (magic == 0) {
        node_t *hit = l.n > 0 ? l.v[0] : NULL;
        kfree(l.v);
        return wrap(d, hit);
    }
    return node_list(d, &l);
}

NATIVE(el_query)
{
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    return query(d, n, argc, argv, magic);
}

/* insertAdjacentHTML / Element / Text: magic 0, 1, 2. */
NATIVE(el_insert_adjacent)
{
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    char where[24];
    js_to_cstr(rt, ARG(0), where, sizeof(where));
    for (char *c = where; *c != '\0'; c++) {
        *c = *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;
    }
    node_t *parent, *ref;
    if (strcmp(where, "beforebegin") == 0) {
        parent = n->parent, ref = n;
    } else if (strcmp(where, "afterbegin") == 0) {
        parent = n, ref = n->first;
    } else if (strcmp(where, "beforeend") == 0) {
        parent = n, ref = NULL;
    } else if (strcmp(where, "afterend") == 0) {
        parent = n->parent, ref = n->next;
    } else {
        return js_throw(rt, js_new_error(rt, "SyntaxError", "The value provided is not one of the four positions"));
    }
    if (parent == NULL) {
        return JS_NULL;
    }
    if (magic == 1) {
        node_t *e = arg_node(ARG(1));
        if (e == NULL) {
            return js_throw_type(rt, "parameter 2 is not of type 'Element'");
        }
        return insert(d, parent, e, ref) < 0 ? JS_EXCEPTION : ARG(1);
    }
    const jsval v = js_to_string(rt, ARG(1));
    if (v == JS_EXCEPTION) {
        return v;
    }
    size_t      len;
    const char *s = js_string_bytes(rt, v, &len);
    node_t     *holder = new_element(d, "#document-fragment", 18);
    if (holder == NULL) {
        return JS_UNDEFINED;
    }
    if (magic == 2) {
        node_t *t = new_text(d, s, len);
        if (t != NULL) {
            t->parent = holder;
            holder->first = holder->last = t;
        }
    } else {
        html_parse_fragment(&d->page->doc, holder, s, len);
    }
    return insert(d, parent, holder, ref) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

NATIVE(el_rect)
{
    (void)argc, (void)argv, (void)magic;
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    int x = 0, y = 0, w = 0, h = 0;
    box_of(d, n, &x, &y, &w, &h);
    /* In the window: the page's scroll taken off. */
    y -= d->s->scroll_y;
    const jsval o = js_new_object(rt);
    int         r = js_root(rt, o);
    js_set(rt, o, "x", js_number(x));
    js_set(rt, o, "y", js_number(y));
    js_set(rt, o, "left", js_number(x));
    js_set(rt, o, "top", js_number(y));
    js_set(rt, o, "width", js_number(w));
    js_set(rt, o, "height", js_number(h));
    js_set(rt, o, "right", js_number(x + w));
    js_set(rt, o, "bottom", js_number(y + h));
    js_unroot(rt, r);
    return o;
}

/* focus (0), blur (1), scrollIntoView (2), submit (3). */
NATIVE(el_action)
{
    (void)argc, (void)argv;
    dom_t  *d = D(rt);
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    web_req_t r;
    memset(&r, 0, sizeof(r));
    switch (magic) {
    case 0:
        if (n->tag == TAG_INPUT || n->tag == TAG_TEXTAREA || n->tag == TAG_SELECT || n->tag == TAG_BUTTON) {
            field_buf(d, n);
            d->page->focus = n;
            r.type         = WREQ_FOCUS;
            r.node         = n;
            script_request(d->s, &r);
        }
        break;
    case 1:
        if (d->page->focus == n) {
            d->page->focus = NULL;
            d->dirty       = 1;
        }
        break;
    case 2: {
        int x, y, w, h;
        if (box_of(d, n, &x, &y, &w, &h)) {
            r.type = WREQ_SCROLL;
            r.y    = y > 10 ? y - 10 : 0;
            script_request(d->s, &r);
        }
        break;
    }
    default:
        r.type = WREQ_SUBMIT;
        r.node = n;
        script_request(d->s, &r);
        break;
    }
    return JS_UNDEFINED;
}

/* -- style ------------------------------------------------------------------------------------------------ *
 *
 * element.style: an object whose properties are the element's style=""
 * declarations, by their camelCase names - reading one finds it in the
 * attribute, writing one rewrites the attribute, and the page is styled
 * again at the end of the turn. */

static const js_class style_class;

static void camel_to_kebab(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    if (strncmp(s, "webkit", 6) == 0 || strncmp(s, "moz", 3) == 0 || strncmp(s, "ms", 2) == 0) {
        out[o++] = '-';
    }
    for (; *s != '\0' && o + 2 < cap; s++) {
        if (*s >= 'A' && *s <= 'Z') {
            out[o++] = '-';
            out[o++] = (char)(*s + 32);
        } else {
            out[o++] = *s;
        }
    }
    out[o] = '\0';
}

/* The value of prop in a declaration list: into out (empty if none). */
static void decl_get(const char *decls, const char *prop, char *out, size_t cap)
{
    out[0] = '\0';
    const size_t pl = strlen(prop);
    for (const char *p = decls; p != NULL && *p != '\0';) {
        while (*p == ' ' || *p == ';' || *p == '\n' || *p == '\t') {
            p++;
        }
        const char *name = p;
        while (*p != '\0' && *p != ':' && *p != ';') {
            p++;
        }
        const char *ne = p;
        while (ne > name && (ne[-1] == ' ' || ne[-1] == '\t')) {
            ne--;
        }
        if (*p != ':') {
            continue;
        }
        p++;
        while (*p == ' ') {
            p++;
        }
        const char *v = p;
        int         paren = 0;
        while (*p != '\0' && (*p != ';' || paren > 0)) {
            paren += *p == '(' ? 1 : *p == ')' ? -1 : 0;
            p++;
        }
        const char *ve = p;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) {
            ve--;
        }
        if ((size_t)(ne - name) == pl && lower_eq(name, prop, pl)) {
            size_t k = (size_t)(ve - v) < cap - 1 ? (size_t)(ve - v) : cap - 1;
            memcpy(out, v, k);
            out[k] = '\0';
        }
    }
}

/* The list with prop set to value (or taken out, if value is empty). */
static void decl_set(dom_t *d, node_t *n, const char *prop, const char *value)
{
    const char *decls = node_attr(n, "style");
    sbuf_t      b     = { 0 };
    const size_t pl   = strlen(prop);
    int          done = 0;
    for (const char *p = decls; p != NULL && *p != '\0';) {
        while (*p == ' ' || *p == ';' || *p == '\n' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p, *name = p;
        while (*p != '\0' && *p != ':' && *p != ';') {
            p++;
        }
        const char *ne = p;
        while (ne > name && (ne[-1] == ' ' || ne[-1] == '\t')) {
            ne--;
        }
        int paren = 0;
        while (*p != '\0' && (*p != ';' || paren > 0)) {
            paren += *p == '(' ? 1 : *p == ')' ? -1 : 0;
            p++;
        }
        const char *end = p;
        if ((size_t)(ne - name) == pl && lower_eq(name, prop, pl)) {
            if (value[0] != '\0' && !done) {
                sb_puts(&b, prop);
                sb_puts(&b, ": ");
                sb_puts(&b, value);
                sb_puts(&b, "; ");
                done = 1;
            }
            continue;
        }
        sb_put(&b, start, (size_t)(end - start));
        sb_puts(&b, "; ");
    }
    if (!done && value[0] != '\0') {
        sb_puts(&b, prop);
        sb_puts(&b, ": ");
        sb_puts(&b, value);
        sb_puts(&b, ";");
    }
    while (b.n > 0 && (b.p[b.n - 1] == ' ' || b.p[b.n - 1] == ';')) {
        b.n--;
    }
    if (b.p != NULL) {
        b.p[b.n] = '\0';
        if (b.n > 0) {
            b.p[b.n++] = ';';
            b.p[b.n]   = '\0';
        }
    }
    set_attr(d, n, "style", b.p != NULL ? b.p : "", b.n);
    kfree(b.p);
}

static int style_get(js_rt *rt, void *ptr, const char *name, jsval *out)
{
    node_t *n = ptr;
    if (strcmp(name, "cssText") == 0) {
        const char *v = node_attr(n, "style");
        *out          = js_cstring(rt, v != NULL ? v : "");
        return 1;
    }
    if (strcmp(name, "length") == 0) {
        int         k = 0;
        const char *v = node_attr(n, "style");
        for (; v != NULL && *v != '\0'; v++) {
            k += *v == ':';
        }
        *out = js_number(k);
        return 1;
    }
    /* Methods and the like come from the prototype. */
    if (strcmp(name, "setProperty") == 0 || strcmp(name, "getPropertyValue") == 0 || strcmp(name, "removeProperty") == 0 ||
        strcmp(name, "item") == 0 || strcmp(name, "constructor") == 0 || strcmp(name, "toString") == 0 ||
        strcmp(name, "valueOf") == 0 || strcmp(name, "hasOwnProperty") == 0 || name[0] == '_') {
        return 0;
    }
    char prop[80], val[300];
    camel_to_kebab(strcmp(name, "cssFloat") == 0 ? "float" : name, prop, sizeof(prop));
    decl_get(node_attr(n, "style"), prop, val, sizeof(val));
    *out = js_cstring(rt, val);
    return 1;
}

static int style_set(js_rt *rt, void *ptr, const char *name, jsval v)
{
    dom_t  *d = D(rt);
    node_t *n = ptr;
    char    val[400];
    if (js_is_nullish(v)) {
        val[0] = '\0';
    } else if (js_to_cstr(rt, v, val, sizeof(val)) < 0) {
        return 1;
    }
    if (strcmp(name, "cssText") == 0) {
        set_attr(d, n, "style", val, strlen(val));
        return 1;
    }
    char prop[80];
    camel_to_kebab(strcmp(name, "cssFloat") == 0 ? "float" : name, prop, sizeof(prop));
    decl_set(d, n, prop, val);
    return 1;
}

static const js_class style_class = { "CSSStyleDeclaration", NULL, NULL, style_get, style_set, NULL, NULL };

/* setProperty (0), getPropertyValue (1), removeProperty (2). */
NATIVE(style_method)
{
    dom_t  *d = D(rt);
    node_t *n = js_host_ptr(this_val, &style_class);
    if (n == NULL) {
        return js_throw_type(rt, "Illegal invocation");
    }
    char prop[80], val[400];
    if (js_to_cstr(rt, ARG(0), prop, sizeof(prop)) < 0) {
        return JS_EXCEPTION;
    }
    if (magic == 1) {
        decl_get(node_attr(n, "style"), prop, val, sizeof(val));
        return js_cstring(rt, val);
    }
    if (magic == 2) {
        decl_get(node_attr(n, "style"), prop, val, sizeof(val));
        const jsval old = js_cstring(rt, val);
        decl_set(d, n, prop, "");
        return old;
    }
    if (js_is_nullish(ARG(1))) {
        val[0] = '\0';
    } else if (js_to_cstr(rt, ARG(1), val, sizeof(val)) < 0) {
        return JS_EXCEPTION;
    }
    decl_set(d, n, prop, val);
    return JS_UNDEFINED;
}

/* -- dataset ------------------------------------------------------------------------------------------- */

static void data_name(const char *camel, char *out, size_t cap)
{
    size_t o = (size_t)ksnprintf(out, cap, "data-");
    for (; *camel != '\0' && o + 2 < cap; camel++) {
        if (*camel >= 'A' && *camel <= 'Z') {
            out[o++] = '-';
            out[o++] = (char)(*camel + 32);
        } else {
            out[o++] = *camel;
        }
    }
    out[o] = '\0';
}

static int dataset_get(js_rt *rt, void *ptr, const char *name, jsval *out)
{
    char attr[120];
    data_name(name, attr, sizeof(attr));
    const char *v = node_attr(ptr, attr);
    if (v == NULL) {
        return 0;
    }
    *out = js_cstring(rt, v);
    return 1;
}

static int dataset_set(js_rt *rt, void *ptr, const char *name, jsval v)
{
    char attr[120];
    data_name(name, attr, sizeof(attr));
    const jsval s = js_to_string(rt, v);
    if (s == JS_EXCEPTION) {
        return 1;
    }
    size_t      len;
    const char *b = js_string_bytes(rt, s, &len);
    set_attr(D(rt), ptr, attr, b, len);
    return 1;
}

static int dataset_del(js_rt *rt, void *ptr, const char *name)
{
    char attr[120];
    data_name(name, attr, sizeof(attr));
    remove_attr(D(rt), ptr, attr);
    return 1;
}

static void dataset_keys(js_rt *rt, void *ptr, void (*add)(js_rt *rt, void *cx, const char *name), void *cx)
{
    const node_t *n = ptr;
    for (const attr_t *a = n->attrs; a != NULL; a = a->next) {
        if (strncmp(a->name, "data-", 5) != 0) {
            continue;
        }
        char   camel[120];
        size_t o = 0;
        for (const char *s = a->name + 5; *s != '\0' && o + 1 < sizeof(camel); s++) {
            if (*s == '-' && s[1] >= 'a' && s[1] <= 'z') {
                camel[o++] = (char)(s[1] - 32);
                s++;
            } else {
                camel[o++] = *s;
            }
        }
        camel[o] = '\0';
        add(rt, cx, camel);
    }
}

static const js_class dataset_class = { "DOMStringMap", NULL, NULL, dataset_get, dataset_set, dataset_del, dataset_keys };

/* style (0) and dataset (1): an object per element, made the first time. */
NATIVE(el_object)
{
    (void)argc, (void)argv;
    node_t *n = this_node(rt, this_val);
    if (n == NULL) {
        return JS_EXCEPTION;
    }
    const char *key = magic == 0 ? "__nyrf_style" : "__nyrf_dataset";
    const jsval had = js_get(rt, this_val, key);
    if (js_is_object(had)) {
        return had;
    }
    jsval proto = JS_UNDEFINED;
    if (magic == 0) {
        proto = js_get(rt, js_global(rt), "CSSStyleDeclaration");
        proto = js_is_object(proto) ? js_get(rt, proto, "prototype") : JS_UNDEFINED;
    }
    const jsval o = js_new_host(rt, magic == 0 ? &style_class : &dataset_class, n,
                                js_is_object(proto) ? proto : js_new_object_proto(rt, JS_NULL));
    js_def_value(rt, this_val, key, o);
    return o;
}

/* -- computed style --------------------------------------------------------------------------------------- */

static void css_rgb(uint32_t c, char *out, size_t cap)
{
    ksnprintf(out, cap, "rgb(%u, %u, %u)", (unsigned)((c >> 16) & 255), (unsigned)((c >> 8) & 255), (unsigned)(c & 255));
}

NATIVE(get_computed_style)
{
    (void)this_val, (void)magic;
    dom_t  *d = D(rt);
    node_t *n = arg_node(ARG(0));
    if (n == NULL) {
        return js_throw_type(rt, "Failed to execute 'getComputedStyle': parameter 1 is not of type 'Element'.");
    }
    fresh_layout(d);
    const style_t *st = n->style;
    const jsval    o  = js_new_object(rt);
    int            r  = js_root(rt, o);
    char           buf[64];
    static const char *const displays[] = { "inline", "block", "none", "list-item", "table", "table-row", "table-cell",
                                            "inline-block", "table-row-group", "table-caption", "flex", "grid" };
    if (st != NULL) {
        js_set(rt, o, "display", js_cstring(rt, st->display < 12 ? displays[st->display] : "block"));
        css_rgb(st->color, buf, sizeof(buf));
        js_set(rt, o, "color", js_cstring(rt, buf));
        if ((st->bg >> 24) == 0) {
            js_set(rt, o, "backgroundColor", js_cstring(rt, "rgba(0, 0, 0, 0)"));
        } else {
            css_rgb(st->bg, buf, sizeof(buf));
            js_set(rt, o, "backgroundColor", js_cstring(rt, buf));
        }
        ksnprintf(buf, sizeof(buf), "%dpx", st->font_size);
        js_set(rt, o, "fontSize", js_cstring(rt, buf));
        js_set(rt, o, "fontWeight", js_cstring(rt, st->bold ? "700" : "400"));
        js_set(rt, o, "fontStyle", js_cstring(rt, st->italic ? "italic" : "normal"));
        js_set(rt, o, "visibility", js_cstring(rt, st->hidden ? "hidden" : "visible"));
        static const char *const aligns[] = { "left", "center", "right", "justify" };
        js_set(rt, o, "textAlign", js_cstring(rt, st->align < 4 ? aligns[st->align] : "left"));
        static const char *const sides[4] = { "Top", "Right", "Bottom", "Left" };
        for (int i = 0; i < 4; i++) {
            char k[32];
            ksnprintf(buf, sizeof(buf), "%dpx", st->margin[i] == LEN_AUTO ? 0 : st->margin[i]);
            ksnprintf(k, sizeof(k), "margin%s", sides[i]);
            js_set(rt, o, k, js_cstring(rt, buf));
            ksnprintf(buf, sizeof(buf), "%dpx", st->padding[i]);
            ksnprintf(k, sizeof(k), "padding%s", sides[i]);
            js_set(rt, o, k, js_cstring(rt, buf));
        }
    }
    int x, y, w, h;
    if (box_of(d, n, &x, &y, &w, &h)) {
        ksnprintf(buf, sizeof(buf), "%dpx", w);
        js_set(rt, o, "width", js_cstring(rt, buf));
        ksnprintf(buf, sizeof(buf), "%dpx", h);
        js_set(rt, o, "height", js_cstring(rt, buf));
    } else {
        js_set(rt, o, "width", js_cstring(rt, "auto"));
        js_set(rt, o, "height", js_cstring(rt, "auto"));
    }
    js_set(rt, o, "position", js_cstring(rt, "static"));
    js_set(rt, o, "opacity", js_cstring(rt, "1"));
    js_unroot(rt, r);
    return o;
}

/* -- the document --------------------------------------------------------------------------------------- */

enum { DOC_ROOT, DOC_HEAD, DOC_BODY, DOC_TITLE, DOC_ACTIVE, DOC_URL };

static node_t *child_tag(node_t *n, int tag)
{
    for (node_t *c = n != NULL ? n->first : NULL; c != NULL; c = c->next) {
        if (c->type == NODE_ELEMENT && c->tag == tag) {
            return c;
        }
    }
    return NULL;
}

static node_t *body_of(dom_t *d)
{
    node_t *root = d->page->doc.root;
    node_t *b    = child_tag(root, TAG_BODY);
    if (b == NULL) {
        /* Pages without a <body> tag: one made, holding what is not head. */
        b = new_element(d, "body", 4);
        if (b != NULL) {
            insert(d, root, b, NULL);
        }
    }
    return b;
}

NATIVE(doc_get)
{
    (void)argc, (void)argv, (void)this_val;
    dom_t *d = D(rt);
    switch (magic) {
    case DOC_ROOT: return wrap(d, d->page->doc.root);
    case DOC_HEAD: {
        node_t *h = child_tag(d->page->doc.root, TAG_HEAD);
        if (h == NULL) {
            h = new_element(d, "head", 4);
            if (h != NULL) {
                insert(d, d->page->doc.root, h, d->page->doc.root->first);
            }
        }
        return wrap(d, h);
    }
    case DOC_BODY: return wrap(d, body_of(d));
    case DOC_TITLE: return js_cstring(rt, d->page->doc.title);
    case DOC_ACTIVE: return d->page->focus != NULL ? wrap(d, d->page->focus) : wrap(d, body_of(d));
    default: return js_cstring(rt, d->s->url);
    }
}

NATIVE(doc_set_title)
{
    (void)this_val, (void)magic;
    dom_t *d = D(rt);
    js_to_cstr(rt, ARG(0), d->page->doc.title, sizeof(d->page->doc.title));
    web_req_t r;
    memset(&r, 0, sizeof(r));
    r.type = WREQ_TITLE;
    script_request(d->s, &r);
    return JS_UNDEFINED;
}

/* getElementById (0), and the queries from the root. */
NATIVE(doc_query)
{
    (void)this_val;
    dom_t *d = D(rt);
    if (magic == 100) {
        char id[200];
        if (js_to_cstr(rt, ARG(0), id, sizeof(id)) < 0) {
            return JS_EXCEPTION;
        }
        return wrap(d, find_id(d, d->page->doc.root, id));
    }
    /* From a node above the root, so the root itself can match. */
    node_t top;
    memset(&top, 0, sizeof(top));
    top.type  = NODE_ELEMENT;
    top.name  = "#document";
    top.first = top.last = d->page->doc.root;
    node_t *saved = d->page->doc.root->parent;
    d->page->doc.root->parent = &top;
    const jsval r = query(d, &top, argc, argv, magic);
    d->page->doc.root->parent = saved;
    return r;
}

/* createElement (0), createTextNode (1), createComment (2), createDocumentFragment (3). */
NATIVE(doc_create)
{
    (void)this_val;
    dom_t *d = D(rt);
    if (magic == 3) {
        return wrap(d, new_element(d, "#document-fragment", 18));
    }
    const jsval v = js_to_string(rt, ARG(0));
    if (v == JS_EXCEPTION) {
        return v;
    }
    size_t      len;
    const char *s = js_string_bytes(rt, v, &len);
    if (magic == 0) {
        if (len == 0 || len > 60) {
            return js_throw(rt, js_new_error(rt, "Error", "InvalidCharacterError: The tag name provided is not a valid name."));
        }
        return wrap(d, new_element(d, s, len));
    }
    node_t *t = new_text(d, magic == 2 ? "" : s, magic == 2 ? 0 : len);
    if (t != NULL && magic == 2) {
        t->checked = COMMENT_MARK;
    }
    return wrap(d, t);
}

/* document.write: what is written goes after the script that writes it, while the page loads. */
NATIVE(doc_write)
{
    (void)this_val;
    dom_t *d = D(rt);
    sbuf_t b = { 0 };
    for (int i = 0; i < argc; i++) {
        const jsval v = js_to_string(rt, argv[i]);
        if (v == JS_EXCEPTION) {
            kfree(b.p);
            return v;
        }
        size_t      len;
        const char *s = js_string_bytes(rt, v, &len);
        sb_put(&b, s, len);
    }
    if (magic == 1) {
        sb_put(&b, "\n", 1);
    }
    node_t *script = arg_node(d->current_script);
    node_t *parent = script != NULL && script->parent != NULL ? script->parent : body_of(d);
    node_t *holder = new_element(d, "#document-fragment", 18);
    if (holder != NULL && parent != NULL && b.p != NULL) {
        html_parse_fragment(&d->page->doc, holder, b.p, b.n);
        insert(d, parent, holder, script != NULL && script->parent == parent ? script->next : NULL);
    }
    kfree(b.p);
    return JS_UNDEFINED;
}

/* -- natives for the prelude ---------------------------------------------------------------------------- */

static void storage_path(dom_t *d, int session, char *out, size_t cap)
{
    /* The origin, made a file name: https://news.example.com:8080 -> https_news.example.com_8080 */
    char   name[200];
    size_t o = 0;
    for (const char *c = d->origin; *c != '\0' && o + 1 < sizeof(name); c++) {
        name[o++] = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '-'
                        ? *c
                        : '_';
    }
    name[o] = '\0';
    ksnprintf(out, cap, "%s/%s%s", STORAGE_DIR, name, session ? ".session" : "");
}

enum { NY_TIMER, NY_CLEAR, NY_HTTP, NY_NAVIGATE, NY_NOW, NY_STORE_LOAD, NY_STORE_SAVE, NY_SCROLL, NY_URL,
       NY_CURRENT_SCRIPT, NY_VIEW, NY_SUBMIT, NY_DIRTY, NY_EVAL_LINK, NY_ORIGIN, NY_COOKIE_GET, NY_COOKIE_SET };

static void timer_add(dom_t *d, int id, uint64_t due)
{
    dtimer_t *t = kmalloc(sizeof(dtimer_t));
    if (t == NULL) {
        return;
    }
    t->id  = id;
    t->due = due;
    dtimer_t **pp = &d->timers;
    while (*pp != NULL && (*pp)->due <= due) {
        pp = &(*pp)->next;
    }
    t->next = *pp;
    *pp     = t;
}

NATIVE(nyrf_native)
{
    (void)this_val;
    dom_t *d = D(rt);
    switch (magic) {
    case NY_TIMER: {
        /* (ms): an id; the prelude's hook is called with it when it is due. */
        double ms = 0;
        if (js_to_number(rt, ARG(0), &ms) < 0) {
            return JS_EXCEPTION;
        }
        if (ms != ms || ms < 0) {
            ms = 0;
        }
        if (ms > 2147483647.0) {
            ms = 2147483647.0;
        }
        const int id = ++d->next_timer;
        timer_add(d, id, now_ms() + (uint64_t)ms);
        return js_number(id);
    }
    case NY_CLEAR: {
        double id = 0;
        js_to_number(rt, ARG(0), &id);
        for (dtimer_t **pp = &d->timers; *pp != NULL; pp = &(*pp)->next) {
            if ((*pp)->id == (int)id) {
                dtimer_t *t = *pp;
                *pp         = t->next;
                kfree(t);
                break;
            }
        }
        return JS_UNDEFINED;
    }
    case NY_HTTP: {
        /* (method, url, headers, body, contentType): an id; the hook gets the answer. */
        sfetch_t *f = kzalloc(sizeof(sfetch_t));
        if (f == NULL) {
            return js_throw_range(rt, "Out of memory");
        }
        js_to_cstr(rt, ARG(0), f->method, sizeof(f->method));
        char rel[URL_MAX];
        js_to_cstr(rt, ARG(1), rel, sizeof(rel));
        if (!url_resolve(d->page->doc.base, rel, f->url, sizeof(f->url))) {
            kfree(f);
            return js_number(-1);
        }
        if (js_is_string(ARG(2))) {
            size_t      n;
            const char *h = js_string_bytes(rt, ARG(2), &n);
            if (n > 0) {
                f->headers = kmalloc(n + 1);
                if (f->headers != NULL) {
                    memcpy(f->headers, h, n + 1);
                }
            }
        }
        if (js_is_string(ARG(3))) {
            size_t      n;
            const char *b = js_string_bytes(rt, ARG(3), &n);
            f->body       = kmalloc(n + 1);
            if (f->body != NULL) {
                memcpy(f->body, b, n + 1);
                f->body_len = n;
            }
        }
        if (js_is_string(ARG(4))) {
            js_to_cstr(rt, ARG(4), f->ctype, sizeof(f->ctype));
        }
        f->id   = ++d->next_fetch;
        f->kind = 0;
        if (script_fetch(d->s, f) < 0) {
            kfree(f->headers);
            kfree(f->body);
            kfree(f);
            return js_number(-1);
        }
        return js_number(f->id);
    }
    case NY_NAVIGATE: {
        /* (url, how): 0 go, 1 reload, 2 back, 3 forward, 4 a new tab. */
        web_req_t r;
        memset(&r, 0, sizeof(r));
        int32_t how = 0;
        js_to_int32(rt, ARG(1), &how);
        r.type = how == 1 ? WREQ_RELOAD : how == 2 ? WREQ_BACK : how == 3 ? WREQ_FORWARD : how == 4 ? WREQ_NEW_TAB : WREQ_NAVIGATE;
        if (r.type == WREQ_NAVIGATE || r.type == WREQ_NEW_TAB) {
            char rel[URL_MAX];
            js_to_cstr(rt, ARG(0), rel, sizeof(rel));
            if (!url_resolve(d->page->doc.base, rel, r.url, sizeof(r.url))) {
                return JS_FALSE;
            }
        }
        script_request(d->s, &r);
        return JS_TRUE;
    }
    case NY_NOW: return js_number((double)timer_now_ns() / 1e6);
    case NY_STORE_LOAD: {
        char path[VFS_PATH_MAX];
        storage_path(d, js_truthy(ARG(0)), path, sizeof(path));
        char    *data = NULL;
        uint64_t len  = 0;
        if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
            /* As the prelude will write an empty store: nothing to save until something is put in it. */
            if (d->saved_storage == NULL) {
                d->saved_storage = kmalloc(3);
                if (d->saved_storage != NULL) {
                    memcpy(d->saved_storage, "{}", 3);
                }
            }
            return JS_NULL;
        }
        const jsval s = js_string(rt, data, (size_t)len);
        if (d->saved_storage == NULL) {
            d->saved_storage = data; /* what is on disk: written again only when it changes */
        } else {
            kfree(data);
        }
        return s;
    }
    case NY_STORE_SAVE: {
        /* (session, json): written if it changed. */
        if (!js_is_string(ARG(1)) || d->origin[0] == '\0') {
            return JS_UNDEFINED;
        }
        size_t      n;
        const char *s = js_string_bytes(rt, ARG(1), &n);
        if (d->saved_storage != NULL && strlen(d->saved_storage) == n && memcmp(d->saved_storage, s, n) == 0) {
            return JS_UNDEFINED;
        }
        kfree(d->saved_storage);
        d->saved_storage = kmalloc(n + 1);
        if (d->saved_storage != NULL) {
            memcpy(d->saved_storage, s, n + 1);
        }
        char path[VFS_PATH_MAX];
        storage_path(d, 0, path, sizeof(path));
        vfs_mkdir_p(STORAGE_DIR, NULL);
        vfs_write_file(path, NULL, s, n, 0);
        return JS_UNDEFINED;
    }
    case NY_SCROLL: {
        double x = 0, y = 0;
        js_to_number(rt, ARG(0), &x);
        js_to_number(rt, ARG(1), &y);
        web_req_t r;
        memset(&r, 0, sizeof(r));
        r.type = WREQ_SCROLL;
        r.x    = x != x ? 0 : (int)x;
        r.y    = y != y ? 0 : (int)y;
        if (js_truthy(ARG(2))) {
            r.y += d->s->scroll_y;
        }
        script_request(d->s, &r);
        return JS_UNDEFINED;
    }
    case NY_URL: return js_cstring(rt, d->s->url);
    case NY_CURRENT_SCRIPT: return d->current_script;
    case NY_VIEW: {
        /* [width, height, scrollY] */
        jsval v[3] = { js_number(d->s->view_w > 0 ? d->s->view_w : d->page->width),
                       js_number(d->s->view_h > 0 ? d->s->view_h : 600), js_number(d->s->scroll_y) };
        const jsval arr = js_new_array(rt, 0);
        for (uint32_t i = 0; i < 3; i++) {
            js_set_index(rt, arr, i, v[i]);
        }
        return arr;
    }
    case NY_SUBMIT: {
        node_t *n = arg_node(ARG(0));
        if (n != NULL) {
            web_req_t r;
            memset(&r, 0, sizeof(r));
            r.type = WREQ_SUBMIT;
            r.node = n;
            script_request(d->s, &r);
        }
        return JS_UNDEFINED;
    }
    case NY_DIRTY: d->dirty = 1; return JS_UNDEFINED;
    case NY_ORIGIN: return js_cstring(rt, d->origin);
    case NY_COOKIE_GET: {
        /* document.cookie: the jar's cookies for this page, HttpOnly ones not shown. */
        char *out = kmalloc(8192);
        if (out == NULL) {
            return js_cstring(rt, "");
        }
        cookie_get_for(d->s->url, out, 8192);
        const jsval v = js_cstring(rt, out);
        kfree(out);
        return v;
    }
    case NY_COOKIE_SET: {
        /* document.cookie = "...": into the jar, as a Set-Cookie from the page would be. */
        char *in = kmalloc(4096);
        if (in != NULL) {
            js_to_cstr(rt, ARG(0), in, 4096);
            cookie_set_from_script(d->s->url, in);
            kfree(in);
        }
        return JS_UNDEFINED;
    }
    default: return JS_UNDEFINED;
    }
}

/* -- scripts ------------------------------------------------------------------------------------------ */

static void report(dom_t *d, const char *where)
{
    char msg[1200];
    js_describe(d->rt, js_exception(d->rt), msg, sizeof(msg));
    char line[1300];
    const int n = ksnprintf(line, sizeof(line), "Uncaught %s%s%s", msg, where != NULL ? " in " : "", where != NULL ? where : "");
    script_console(d->s, JS_ERROR, line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
}

static void turn_begin(dom_t *d)
{
    d->turn_start_us = timer_now_ns() / 1000;
}

static int is_js_type(const node_t *n)
{
    const char *t = node_attr(n, "type");
    if (t == NULL || t[0] == '\0') {
        return 1;
    }
    static const char *const ok[] = { "text/javascript", "application/javascript", "text/ecmascript",
                                      "application/ecmascript", "text/jscript", "text/livescript",
                                      "application/x-javascript", "text/x-javascript" };
    for (unsigned i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) {
        if (lower_eq(t, ok[i], strlen(ok[i])) && strlen(t) >= strlen(ok[i])) {
            return 1;
        }
    }
    return 0;
}

#define SCRIPT_RAN 0x5352 /* a script element's checked field, once it has run */

static void run_source(dom_t *d, node_t *script, const char *src, size_t len, const char *file)
{
    /* A script a script inserts runs inside it: its own errors are its own,
     * and the promise jobs wait for the outer one to finish. */
    const jsval outer = d->current_script;
    d->current_script = script != NULL ? wrap(d, script) : JS_NULL;
    if (d->nesting++ == 0) {
        turn_begin(d);
    }
    if (js_eval(d->rt, src, len, file, NULL) < 0) {
        report(d, NULL);
    }
    d->current_script = outer;
    if (--d->nesting == 0) {
        js_run_jobs(d->rt);
    }
}

/* A script's load or error event, for the page's onload= and listeners. */
static void script_event(dom_t *d, node_t *script, const char *type)
{
    if (!js_is_function(d->hook_input)) {
        return;
    }
    jsval args[3] = { js_cstring(d->rt, "element"), wrap(d, script), js_cstring(d->rt, type) };
    turn_begin(d);
    if (js_call(d->rt, d->hook_input, JS_UNDEFINED, 3, args, NULL) < 0) {
        report(d, NULL);
    }
}

static int fetch_text(dom_t *d, const char *url, char **out, size_t *len)
{
    http_req_t      q;
    http_response_t r;
    memset(&q, 0, sizeof(q));
    q.url        = url;
    q.max        = (size_t)8 << 20;
    q.timeout_ms = 15000;
    /* The network may take a while: the page is free meanwhile. */
    const int depth  = script_drop(d->s);
    const int failed = http_send(&q, &r) != 0 || r.status < 200 || r.status >= 300 || r.body == NULL;
    script_retake(d->s, depth);
    if (failed) {
        http_free(&r);
        return -1;
    }
    *out   = (char *)r.body;
    *len   = r.len;
    r.body = NULL;
    http_free(&r);
    return 0;
}

static void run_script_element(dom_t *d, node_t *n)
{
    if (n->checked == SCRIPT_RAN || !is_js_type(n)) {
        if (n->checked != SCRIPT_RAN && node_attr(n, "type") != NULL && lower_eq(node_attr(n, "type"), "module", 6)) {
            static const char msg[] = "A module script was skipped: modules are not supported.";
            script_console(d->s, JS_WARN, msg, sizeof(msg) - 1);
        }
        n->checked = SCRIPT_RAN;
        return;
    }
    n->checked      = SCRIPT_RAN;
    const char *src = node_attr(n, "src");
    if (src != NULL && src[0] != '\0') {
        char url[URL_MAX];
        if (!url_resolve(d->page->doc.base, src, url, sizeof(url))) {
            return;
        }
        if (!d->loading) {
            /* Added later by a script: fetched on the side, run when it comes. */
            sfetch_t *f = kzalloc(sizeof(sfetch_t));
            if (f == NULL) {
                return;
            }
            ksnprintf(f->url, sizeof(f->url), "%s", url);
            f->id   = ++d->next_fetch;
            f->kind = 1;
            f->node = n;
            if (script_fetch(d->s, f) < 0) {
                kfree(f);
            }
            return;
        }
        char  *text;
        size_t len;
        if (fetch_text(d, url, &text, &len) < 0) {
            char msg[URL_MAX + 40];
            const int k = ksnprintf(msg, sizeof(msg), "Failed to load script %s", url);
            script_console(d->s, JS_ERROR, msg, (size_t)k);
            script_event(d, n, "error");
            return;
        }
        run_source(d, n, text, len, url);
        kfree(text);
        script_event(d, n, "load");
        return;
    }
    sbuf_t b = { 0 };
    text_of(n, &b, 0);
    if (b.p != NULL) {
        char file[URL_MAX + 16];
        ksnprintf(file, sizeof(file), "%s", d->s->url);
        run_source(d, n, b.p, b.n, file);
    }
    kfree(b.p);
}

/* A script element put into the page by a script runs then (if it has not before). */
static void run_inserted_scripts(dom_t *d, node_t *n)
{
    if (d->loading > 1 || !connected(d, n)) {
        return;
    }
    if (n->type == NODE_ELEMENT && n->tag == TAG_SCRIPT) {
        if (n->checked != SCRIPT_RAN && (node_attr(n, "src") != NULL || n->first != NULL)) {
            run_script_element(d, n);
        }
        return;
    }
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_ELEMENT) {
            run_inserted_scripts(d, c);
        }
    }
}

/* defer and async: run after the others (async ones as if deferred). */
static int deferred(const node_t *n)
{
    const char *src = node_attr(n, "src");
    return src != NULL && src[0] != '\0' && (node_attr(n, "defer") != NULL || node_attr(n, "async") != NULL);
}

/* Every script in the page, in order - those that wait for the page first,
 * then the deferred: the tree is walked again after each, since a script
 * may add or remove others. */
static void run_page_scripts(dom_t *d)
{
    for (;;) {
        node_t *next = NULL, *n = d->page->doc.root;
        while (n != NULL && next == NULL) {
            if (n->type == NODE_ELEMENT && n->tag == TAG_SCRIPT && n->checked != SCRIPT_RAN &&
                (d->pass == 1 || !deferred(n))) {
                next = n;
                break;
            }
            if (n->first != NULL) {
                n = n->first;
                continue;
            }
            while (n != NULL && n->next == NULL) {
                n = n->parent;
            }
            n = n != NULL ? n->next : NULL;
        }
        if (d->s->stop) {
            return;
        }
        if (next == NULL) {
            if (d->pass == 1) {
                return;
            }
            d->pass = 1;
            continue;
        }
        d->loading = 2; /* scripts it inserts wait for this walk */
        run_script_element(d, next);
        d->loading = 1;
    }
}

/* -- the prelude's hooks --------------------------------------------------------------------------------- */

static void call_hook(dom_t *d, jsval hook, int argc, jsval *argv)
{
    if (!js_is_function(hook)) {
        return;
    }
    turn_begin(d);
    js_set_budget(d->rt, 0);
    if (js_call(d->rt, hook, JS_UNDEFINED, argc, argv, NULL) < 0) {
        report(d, NULL);
    }
}

static const char *const event_names[] = { "click", "link", "submit", "input", "change", "keydown", "keyup", "focus",
                                           "blur", "scroll", "resize", "hashchange" };

static void deliver_event(dom_t *d, const web_event_t *e)
{
    js_rt *rt = d->rt;
    if (e->type == WEV_LOAD) {
        jsval a[1] = { js_cstring(rt, "load") };
        call_hook(d, d->hook_input, 1, a);
        return;
    }
    if (e->type < 0 || e->type > WEV_HASH) {
        return;
    }
    const jsval info = js_new_object(rt);
    int         h    = js_root(rt, info);
    js_set(rt, info, "x", js_number(e->x));
    js_set(rt, info, "y", js_number(e->y - d->s->scroll_y));
    js_set(rt, info, "pageY", js_number(e->y));
    js_set(rt, info, "key", js_number(e->key));
    js_set(rt, info, "mods", js_number(e->mods));
    js_set(rt, info, "text", js_cstring(rt, e->text));
    js_set(rt, info, "field", e->field != NULL ? wrap(d, e->field) : JS_NULL);
    jsval a[4] = { js_cstring(rt, event_names[e->type]), e->target != NULL ? wrap(d, e->target) : JS_NULL, info,
                   JS_UNDEFINED };
    call_hook(d, d->hook_input, 3, a);
    js_unroot(rt, h);
}

static void deliver_fetch(dom_t *d, sfetch_t *f)
{
    js_rt *rt = d->rt;
    if (f->kind == 1) {
        /* A script added by a script: run it now it is here. */
        node_t *n = f->node;
        if (!f->failed && f->r.status >= 200 && f->r.status < 300 && f->r.body != NULL) {
            run_source(d, n, (const char *)f->r.body, f->r.len, f->url);
            script_event(d, n, "load");
        } else {
            script_event(d, n, "error");
        }
        return;
    }
    jsval a[7];
    a[0] = js_number(f->id);
    a[1] = js_number(f->failed ? 0 : f->r.status);
    a[2] = js_cstring(rt, f->r.url[0] != '\0' ? f->r.url : f->url);
    a[3] = js_cstring(rt, f->r.head != NULL ? f->r.head : "");
    int h3 = js_root(rt, a[3]);
    a[4] = f->r.body != NULL ? js_string(rt, (const char *)f->r.body, f->r.len) : js_cstring(rt, "");
    int h4 = js_root(rt, a[4]);
    a[5] = f->failed ? js_cstring(rt, f->r.error[0] != '\0' ? f->r.error : "network error") : JS_NULL;
    a[6] = js_cstring(rt, f->r.type);
    call_hook(d, d->hook_http, 7, a);
    js_unroot(rt, h3);
    js_unroot(rt, h4);
}

/* -- rendering --------------------------------------------------------------------------------------------- */

static void hide_noscript(node_t *n)
{
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type != NODE_ELEMENT) {
            continue;
        }
        if (c->tag == TAG_NOSCRIPT && c->style != NULL) {
            c->style->display = D_NONE;
        }
        hide_noscript(c);
    }
}

/* Styles and layout, again, from the tree as it stands. */
static void render(dom_t *d)
{
    page_t *p = d->page;
    if (p->doc.root == NULL) {
        return;
    }
    css_apply(d->s->css, &p->doc);
    hide_noscript(p->doc.root);
    if (p->width > 0) {
        layout_page(p, p->width);
    }
    d->dirty          = 0;
    d->last_render_ms = now_ms();
    script_redraw(d->s);
}

/* -- making the realm --------------------------------------------------------------------------------------- */

static jsval make_proto(dom_t *d, const char *ctor_name, jsval parent)
{
    js_rt      *rt    = d->rt;
    const jsval proto = js_is_object(parent) ? js_new_object_proto(rt, parent) : js_new_object(rt);
    int         h     = js_root(rt, proto);
    /* A constructor of that name, which pages test against with instanceof. */
    char src[200];
    ksnprintf(src, sizeof(src), "(function %s() { throw new TypeError('Illegal constructor'); })", ctor_name);
    jsval ctor;
    if (js_eval(rt, src, strlen(src), "<dom>", &ctor) == 0 && js_is_function(ctor)) {
        js_set(rt, ctor, "prototype", proto);
        js_def_value(rt, proto, "constructor", ctor);
        js_def_value(rt, js_global(rt), ctor_name, ctor);
    }
    js_unroot(rt, h);
    return proto;
}

static void alias_ctor(dom_t *d, const char *name, jsval proto)
{
    js_rt *rt  = d->rt;
    char   src[200];
    ksnprintf(src, sizeof(src), "(function %s() { throw new TypeError('Illegal constructor'); })", name);
    jsval ctor;
    if (js_eval(rt, src, strlen(src), "<dom>", &ctor) == 0 && js_is_function(ctor)) {
        js_set(rt, ctor, "prototype", proto);
        js_def_value(rt, js_global(rt), name, ctor);
    }
}

static int setup(dom_t *d)
{
    js_host_t host;
    memset(&host, 0, sizeof(host));
    host.alloc      = h_alloc;
    host.free       = h_free;
    host.now_ms     = h_now;
    host.mono_us    = h_mono_us;
    host.tz_minutes = h_tz;
    host.print      = h_print;
    host.random     = h_random;
    host.stack_size = 480 * 1024;
    d->rt           = js_rt_new(&host, d, HEAP_LIMIT);
    if (d->rt == NULL) {
        return -1;
    }
    js_rt *rt = d->rt;
    js_set_marker(rt, dom_mark);
    js_set_interrupt(rt, dom_interrupt);
    url_t u;
    if (url_parse(d->s->url, &u)) {
        if ((strcmp(u.scheme, "https") == 0 && u.port == 443) || (strcmp(u.scheme, "http") == 0 && u.port == 80)) {
            ksnprintf(d->origin, sizeof(d->origin), "%s://%s", u.scheme, u.host);
        } else {
            ksnprintf(d->origin, sizeof(d->origin), "%s://%s:%u", u.scheme, u.host, (unsigned)u.port);
        }
    }
    const jsval g = js_global(rt);
    d->proto_node = make_proto(d, "Node", JS_UNDEFINED);
    d->proto_el   = make_proto(d, "Element", d->proto_node);
    d->proto_text = make_proto(d, "CharacterData", d->proto_node);
    d->proto_doc  = make_proto(d, "Document", d->proto_node);
    alias_ctor(d, "HTMLElement", d->proto_el);
    alias_ctor(d, "Text", d->proto_text);
    alias_ctor(d, "Comment", d->proto_text);
    alias_ctor(d, "HTMLDocument", d->proto_doc);
    alias_ctor(d, "DocumentFragment", d->proto_el);
    static const char *const tags[] = { "HTMLDivElement", "HTMLSpanElement", "HTMLAnchorElement", "HTMLInputElement",
                                        "HTMLButtonElement", "HTMLFormElement", "HTMLImageElement", "HTMLSelectElement",
                                        "HTMLTextAreaElement", "HTMLScriptElement", "HTMLLIElement", "HTMLUListElement",
                                        "HTMLTableElement", "HTMLParagraphElement", "HTMLHeadingElement",
                                        "HTMLCanvasElement", "HTMLVideoElement", "HTMLIFrameElement", "HTMLLabelElement",
                                        "HTMLOptionElement", "HTMLBodyElement", "HTMLHtmlElement", "HTMLHeadElement",
                                        "HTMLLinkElement", "HTMLStyleElement", "HTMLMetaElement", "SVGElement",
                                        "HTMLTemplateElement", "HTMLPreElement", "HTMLTableRowElement",
                                        "HTMLTableCellElement", "HTMLUnknownElement" };
    for (unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        alias_ctor(d, tags[i], d->proto_el);
    }
    /* NodeList: arrays with item(). */
    {
        jsval proto;
        const char src[] = "(function(){ const p = Object.create(Array.prototype);"
                           " Object.defineProperty(p, 'item', { value: function (i) { return this[i] ?? null; } });"
                           " return p; })()";
        if (js_eval(rt, src, sizeof(src) - 1, "<dom>", &proto) == 0) {
            d->proto_list = proto;
        }
    }
    const jsval pn = d->proto_node, pe = d->proto_el, pt = d->proto_text;
    static const struct {
        const char *name;
        int         magic, settable;
    } node_props[] = { { "nodeType", N_TYPE, 0 }, { "nodeName", N_NAME, 0 }, { "nodeValue", N_VALUE, 1 },
                       { "textContent", N_TEXT, 1 }, { "parentNode", N_PARENT, 0 }, { "parentElement", N_PARENT_EL, 0 },
                       { "childNodes", N_CHILDREN_ALL, 0 }, { "firstChild", N_FIRST, 0 }, { "lastChild", N_LAST, 0 },
                       { "nextSibling", N_NEXT, 0 }, { "previousSibling", N_PREV, 0 }, { "ownerDocument", N_OWNER, 0 },
                       { "isConnected", N_CONNECTED, 0 } };
    for (unsigned i = 0; i < sizeof(node_props) / sizeof(node_props[0]); i++) {
        js_def_accessor(rt, pn, node_props[i].name, node_get, node_props[i].settable ? node_set : NULL, node_props[i].magic);
    }
    js_def_accessor(rt, pt, "data", node_get, node_set, N_VALUE);
    js_def_func(rt, pn, "appendChild", node_op, 1, 0);
    js_def_func(rt, pn, "removeChild", node_op, 1, 1);
    js_def_func(rt, pn, "insertBefore", node_op, 2, 2);
    js_def_func(rt, pn, "replaceChild", node_op, 2, 3);
    js_def_func(rt, pn, "contains", node_op, 1, 4);
    js_def_func(rt, pn, "cloneNode", node_op, 1, 5);
    js_def_func(rt, pn, "hasChildNodes", node_op, 0, 6);
    static const struct {
        const char *name;
        int         magic, settable;
    } el_props[] = { { "tagName", E_TAG, 0 }, { "localName", E_TAG, 0 }, { "id", E_ID, 1 }, { "className", E_CLASS, 1 },
                     { "innerHTML", E_INNER, 1 }, { "outerHTML", E_OUTER, 1 }, { "innerText", E_INNERTEXT, 1 },
                     { "children", E_CHILDREN, 0 }, { "firstElementChild", E_FIRST_EL, 0 },
                     { "lastElementChild", E_LAST_EL, 0 }, { "nextElementSibling", E_NEXT_EL, 0 },
                     { "previousElementSibling", E_PREV_EL, 0 }, { "childElementCount", E_COUNT, 0 },
                     { "value", E_VALUE, 1 }, { "defaultValue", E_DEFAULT_VALUE, 1 }, { "checked", E_CHECKED, 1 },
                     { "selected", E_CHECKED, 1 }, { "selectedIndex", E_SEL_INDEX, 1 },
                     { "offsetWidth", E_OFFSET_W, 0 }, { "offsetHeight", E_OFFSET_H, 0 }, { "offsetLeft", E_OFFSET_L, 0 },
                     { "offsetTop", E_OFFSET_T, 0 }, { "clientWidth", E_CLIENT_W, 0 }, { "clientHeight", E_CLIENT_H, 0 },
                     { "scrollWidth", E_SCROLL_W, 0 }, { "scrollHeight", E_SCROLL_H, 0 }, { "scrollTop", E_SCROLL_T, 1 },
                     { "scrollLeft", E_SCROLL_L, 0 }, { "attributes", E_ATTRS, 0 } };
    for (unsigned i = 0; i < sizeof(el_props) / sizeof(el_props[0]); i++) {
        js_def_accessor(rt, pe, el_props[i].name, el_get, el_props[i].settable ? el_set : NULL, el_props[i].magic);
    }
    static const char *const attr_fns[] = { "getAttribute", "setAttribute", "removeAttribute", "hasAttribute",
                                            "toggleAttribute", "getAttributeNames" };
    for (int i = 0; i < 6; i++) {
        js_def_func(rt, pe, attr_fns[i], el_attr, i == 1 ? 2 : 1, i);
    }
    static const char *const query_fns[] = { "querySelector", "querySelectorAll", "matches", "closest",
                                             "getElementsByTagName", "getElementsByClassName", "getElementsByName" };
    for (int i = 0; i < 7; i++) {
        js_def_func(rt, pe, query_fns[i], el_query, 1, i);
    }
    js_def_func(rt, pe, "webkitMatchesSelector", el_query, 1, 2);
    js_def_func(rt, pe, "insertAdjacentHTML", el_insert_adjacent, 2, 0);
    js_def_func(rt, pe, "insertAdjacentElement", el_insert_adjacent, 2, 1);
    js_def_func(rt, pe, "insertAdjacentText", el_insert_adjacent, 2, 2);
    js_def_func(rt, pe, "getBoundingClientRect", el_rect, 0, 0);
    js_def_func(rt, pe, "focus", el_action, 0, 0);
    js_def_func(rt, pe, "blur", el_action, 0, 1);
    js_def_func(rt, pe, "scrollIntoView", el_action, 0, 2);
    js_def_func(rt, pe, "__submit", el_action, 0, 3);
    js_def_accessor(rt, pe, "style", el_object, NULL, 0);
    js_def_accessor(rt, pe, "dataset", el_object, NULL, 1);

    /* The document. */
    d->document = js_new_host(rt, &doc_class, d->page, d->proto_doc);
    js_def_value(rt, g, "document", d->document);
    const jsval pd = d->proto_doc;
    js_def_accessor(rt, pd, "documentElement", doc_get, NULL, DOC_ROOT);
    js_def_accessor(rt, pd, "head", doc_get, NULL, DOC_HEAD);
    js_def_accessor(rt, pd, "body", doc_get, NULL, DOC_BODY);
    js_def_accessor(rt, pd, "title", doc_get, doc_set_title, DOC_TITLE);
    js_def_accessor(rt, pd, "activeElement", doc_get, NULL, DOC_ACTIVE);
    js_def_accessor(rt, pd, "URL", doc_get, NULL, DOC_URL);
    js_def_accessor(rt, pd, "documentURI", doc_get, NULL, DOC_URL);
    js_def_func(rt, pd, "getElementById", doc_query, 1, 100);
    for (int i = 0; i < 7; i++) {
        if (i == 2 || i == 3) {
            continue;
        }
        js_def_func(rt, pd, query_fns[i], doc_query, 1, i);
    }
    js_def_func(rt, pd, "createElement", doc_create, 1, 0);
    js_def_func(rt, pd, "createElementNS", doc_create, 2, 0);
    js_def_func(rt, pd, "createTextNode", doc_create, 1, 1);
    js_def_func(rt, pd, "createComment", doc_create, 1, 2);
    js_def_func(rt, pd, "createDocumentFragment", doc_create, 0, 3);
    js_def_func(rt, pd, "write", doc_write, 1, 0);
    js_def_func(rt, pd, "writeln", doc_write, 1, 1);
    js_def_func(rt, g, "getComputedStyle", get_computed_style, 1, 0);
    {
        jsval ctor = JS_UNDEFINED;
        const char src[] = "(function CSSStyleDeclaration() { throw new TypeError('Illegal constructor'); })";
        if (js_eval(rt, src, sizeof(src) - 1, "<dom>", &ctor) == 0) {
            const jsval sp = js_new_object(rt);
            js_set(rt, ctor, "prototype", sp);
            js_def_func(rt, sp, "setProperty", style_method, 2, 0);
            js_def_func(rt, sp, "getPropertyValue", style_method, 1, 1);
            js_def_func(rt, sp, "removeProperty", style_method, 1, 2);
            js_def_value(rt, g, "CSSStyleDeclaration", ctor);
        }
    }
    /* __nyrf: what the prelude builds on. */
    const jsval ny = js_new_object(rt);
    js_def_value(rt, g, "__nyrf", ny);
    static const struct {
        const char *name;
        int         magic, nargs;
    } natives[] = { { "timer", NY_TIMER, 1 }, { "clearTimer", NY_CLEAR, 1 }, { "http", NY_HTTP, 5 },
                    { "navigate", NY_NAVIGATE, 2 }, { "now", NY_NOW, 0 }, { "storeLoad", NY_STORE_LOAD, 1 },
                    { "storeSave", NY_STORE_SAVE, 2 }, { "scroll", NY_SCROLL, 3 }, { "url", NY_URL, 0 },
                    { "currentScript", NY_CURRENT_SCRIPT, 0 }, { "view", NY_VIEW, 0 }, { "submit", NY_SUBMIT, 1 },
                    { "dirty", NY_DIRTY, 0 }, { "origin", NY_ORIGIN, 0 }, { "cookieGet", NY_COOKIE_GET, 0 },
                    { "cookieSet", NY_COOKIE_SET, 1 } };
    for (unsigned i = 0; i < sizeof(natives) / sizeof(natives[0]); i++) {
        js_def_func(rt, ny, natives[i].name, nyrf_native, natives[i].nargs, natives[i].magic);
    }
    js_def_value(rt, g, "window", g);
    js_def_value(rt, g, "self", g);

    /* The prelude: the rest of the browser's objects, in JavaScript. */
    char    *src = NULL;
    uint64_t len = 0;
    if (vfs_read_file(PRELUDE, NULL, &src, &len) == VFS_OK) {
        turn_begin(d);
        if (js_eval(rt, src, (size_t)len, PRELUDE, NULL) < 0) {
            report(d, "the prelude");
        }
        kfree(src);
    } else {
        static const char msg[] = "No " PRELUDE ": pages get a bare DOM.";
        script_console(d->s, JS_WARN, msg, sizeof(msg) - 1);
    }
    d->hook_input   = js_get(rt, ny, "onInput");
    d->hook_timer   = js_get(rt, ny, "onTimer");
    d->hook_http    = js_get(rt, ny, "onHttp");
    d->hook_storage = js_get(rt, ny, "onTurn");
    return 0;
}

/* -- the loop ------------------------------------------------------------------------------------------- */

static void end_turn(dom_t *d)
{
    js_run_jobs(d->rt);
    /* The prelude saves what storage changed, and the like. */
    if (js_is_function(d->hook_storage)) {
        turn_begin(d);
        if (js_call(d->rt, d->hook_storage, JS_UNDEFINED, 0, NULL, NULL) < 0) {
            report(d, NULL);
        }
    }
    if (d->dirty && now_ms() - d->last_render_ms >= 15) {
        render(d);
    }
}

void dom_main(script_t *s)
{
    dom_t *d = kzalloc(sizeof(dom_t));
    if (d == NULL) {
        return;
    }
    d->s           = s;
    d->page        = s->page;
    d->current_script = JS_NULL;
    d->proto_list  = JS_UNDEFINED;
    s->dom         = d;
    script_lock(s);
    if (setup(d) < 0) {
        static const char msg[] = "No memory for the page's scripts.";
        script_console(s, JS_ERROR, msg, sizeof(msg) - 1);
        script_unlock(s);
        kfree(d);
        s->dom = NULL;
        return;
    }
    /* A CPU fault in the engine or a native ends this page's scripts, not
     * the machine (catch.h). The realm is left as it is - its memory may
     * be what went wrong, and freeing it could fault again - and the page
     * stays as the scripts last left it, without them. */
    fault_catch_t fc;
    if (fault_catch(&fc) != 0) {
        const char *what = fc.vector == 14  ? "a page fault"
                           : fc.vector == 13 ? "a protection fault"
                           : fc.vector == 0  ? "a division by zero"
                           : fc.vector == 6  ? "an invalid instruction"
                                             : "a CPU exception";
        char      msg[200];
        const int n = ksnprintf(msg, sizeof(msg),
                                "This page's scripts were stopped: the script engine hit %s (at %llx, address %llx). "
                                "The page stays as it is.",
                                what, (unsigned long long)fc.fault_rip, (unsigned long long)fc.addr);
        script_console(s, JS_ERROR, msg, n > 0 ? (size_t)n : 0);
        script_drop_mine(s);
        s->dom = NULL;
        return;
    }
    fault_catch_arm(&fc);
    /* At load: every script, then DOMContentLoaded; then the page goes to be laid out. */
    d->loading = 1;
    run_page_scripts(d);
    d->loading = 0;
    {
        jsval a[1] = { js_cstring(d->rt, "DOMContentLoaded") };
        call_hook(d, d->hook_input, 1, a);
    }
    js_run_jobs(d->rt);
    if (d->dirty) {
        css_apply(s->css, &d->page->doc);
        d->dirty = 0;
    }
    hide_noscript(d->page->doc.root);
    s->ready = 1;
    sched_wake_all(&s->ready_q);
    script_unlock(s);

    while (!s->stop) {
        /* Until something is due. */
        uint64_t wait = 0;
        if (d->timers != NULL) {
            const uint64_t now = now_ms();
            wait               = d->timers->due > now ? d->timers->due - now : 0;
            if (wait == 0) {
                wait = 1;
            }
        }
        if (d->dirty) {
            wait = 16;
        }
        script_wait(s, d->timers != NULL || d->dirty ? wait : 0);
        if (s->stop) {
            break;
        }
        script_lock(s);
        web_event_t e;
        int         budget = 32;
        while (budget-- > 0 && !s->stop && script_next_event(s, &e)) {
            deliver_event(d, &e);
            js_run_jobs(d->rt);
        }
        sfetch_t *f;
        while (!s->stop && (f = script_fetch_done(s)) != NULL) {
            deliver_fetch(d, f);
            js_run_jobs(d->rt);
            http_free(&f->r);
            kfree(f->headers);
            kfree(f->body);
            kfree(f);
        }
        /* The timers due now: a few at a time, so input is never far behind. */
        const uint64_t now = now_ms();
        for (int k = 0; k < 64 && d->timers != NULL && d->timers->due <= now && !s->stop; k++) {
            dtimer_t *t = d->timers;
            d->timers   = t->next;
            jsval a[1]  = { js_number(t->id) };
            kfree(t);
            call_hook(d, d->hook_timer, 1, a);
            js_run_jobs(d->rt);
        }
        if (!s->stop) {
            end_turn(d);
        }
        script_unlock(s);
    }

    /* Let go: the realm and everything it held. */
    js_rt_free(d->rt);
    while (d->timers != NULL) {
        dtimer_t *t = d->timers;
        d->timers   = t->next;
        kfree(t);
    }
    kfree(d->wkey);
    kfree(d->wval);
    kfree(d->saved_storage);
    kfree(d);
    s->dom = NULL;
    fault_catch_arm(NULL);
}
