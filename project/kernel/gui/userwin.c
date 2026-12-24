/* Windows for programs. See include/kernel/userwin.h.
 *
 * Three parties touch a program's window, all on CPU 0: the program, in its
 * system calls; the desktop's task, which owns every window_t; and the
 * scheduler between them, which may switch from one to the other at any
 * tick. So the program never touches a window_t itself. It asks - open,
 * close, a new title - through the desktop's request queue and waits for
 * the answer; and the one thing it does do to a window directly, copying
 * presented pixels into its content, happens a few rows at a time with
 * preemption held back, the window looked up again each time, so a window
 * the person closed meanwhile is never written to after it is gone.
 *
 * Events go the other way: the window's callbacks, on the desktop's task,
 * put them in a ring of the window's own and wake the program if it waits.
 * A move of the pointer that follows another still unread replaces it, as
 * the input queue does, so a slow program sees where the pointer is rather
 * than everywhere it has been.
 *
 * A program's windows are numbered from 1 by their slot, the place their
 * buffer takes in its address space; a program has four. */

#include "priv.h"

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/png.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/userwin.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>

#define UW_MAX      16
#define UW_PER_PROC 4
#define UW_EVENTS   256
#define UW_BASE     0x0000600000000000ULL /* the buffers' place in a program, well clear of its heap and stack */
#define UW_SPAN     0x0000000040000000ULL /* a gigabyte of addresses each */
#define ROWS        24                     /* copied with preemption held back, at a time */

#define WANT_OPEN  0x01
#define WANT_CLOSE 0x02
#define WANT_TITLE 0x04

typedef struct {
    int          used;
    int          pid, slot;
    uint64_t     space;
    void        *block;     /* the buffer, kmalloc'd ... */
    uint32_t    *px;        /* ... from its first whole page */
    uint64_t     pages;
    int          bw, bh;    /* the buffer's size; its stride is bw */
    app_t        app;
    char         name[64];
    char         title[64];
    window_t    *win;       /* NULL while none is open */
    int          open;      /* the program holds it open */
    int          want;      /* WANT_*, asked of the desktop */
    int          refused;   /* the desktop could not open it */
    int          dead;      /* the program has ended */
    int          cw, ch;    /* the content's size, as the program was last told */
    uwin_event_t ring[UW_EVENTS];
    int          head, tail;
    waitq_t      wq;
} uwin_t;

static uwin_t wins[UW_MAX];

static uwin_t *find(int pid, int handle)
{
    for (int i = 0; i < UW_MAX; i++) {
        uwin_t *u = &wins[i];
        if (u->used && !u->dead && u->pid == pid && u->slot + 1 == handle) {
            return u;
        }
    }
    return NULL;
}

/* -- events, from the desktop's task --------------------------------------------------------- */

static void push(uwin_t *u, const uwin_event_t *e)
{
    const uint64_t f = irq_save();
    const int      last = (u->tail + UW_EVENTS - 1) % UW_EVENTS;
    if (e->type == UWE_MOUSE_MOVE && u->head != u->tail && u->ring[last].type == UWE_MOUSE_MOVE) {
        u->ring[last] = *e;
    } else if ((u->tail + 1) % UW_EVENTS != u->head) {
        u->ring[u->tail] = *e;
        u->tail          = (u->tail + 1) % UW_EVENTS;
    }
    irq_restore(f);
    sched_wake_all(&u->wq);
}

static uwin_t *of(window_t *w)
{
    return w != NULL ? w->priv : NULL;
}

static void w_event(window_t *w, const gui_event_t *g)
{
    uwin_t *u = of(w);
    if (u == NULL || u->dead) {
        return;
    }
    uwin_event_t e = { .x = g->x, .y = g->y, .buttons = g->buttons, .button = g->button, .wheel = g->wheel,
                       .clicks = (uint32_t)g->clicks, .mods = g->mods, .time_ns = timer_now_ns() };
    switch (g->type) {
    case GUI_MOUSE_DOWN: e.type = UWE_MOUSE_DOWN; break;
    case GUI_MOUSE_UP: e.type = UWE_MOUSE_UP; break;
    case GUI_MOUSE_MOVE: e.type = UWE_MOUSE_MOVE; break;
    case GUI_WHEEL: e.type = UWE_WHEEL; break;
    case GUI_FOCUS: e.type = UWE_FOCUS; break;
    case GUI_BLUR: e.type = UWE_BLUR; break;
    case GUI_LEAVE: e.type = UWE_LEAVE; break;
    default: return;
    }
    push(u, &e);
}

static void w_key(window_t *w, const input_event_t *ev)
{
    uwin_t *u = of(w);
    if (u == NULL || u->dead || ev->source == INPUT_SOURCE_MOUSE) {
        return;
    }
    const uwin_event_t e = { .type = ev->pressed ? UWE_KEY_DOWN : UWE_KEY_UP, .key = ev->key,
                             .mods = input_modifiers(), .time_ns = timer_now_ns() };
    push(u, &e);
}

static void w_resized(window_t *w)
{
    uwin_t *u = of(w);
    if (u == NULL || u->dead) {
        return;
    }
    u->cw = w->content->w < u->bw ? w->content->w : u->bw;
    u->ch = w->content->h < u->bh ? w->content->h : u->bh;
    const uwin_event_t e = { .type = UWE_RESIZE, .x = u->cw, .y = u->ch, .time_ns = timer_now_ns() };
    push(u, &e);
}

static void w_close(window_t *w)
{
    uwin_t *u = of(w);
    if (u == NULL) {
        return;
    }
    sched_preempt_disable();
    u->win = NULL;
    w->priv = NULL;
    sched_preempt_enable();
    if (u->dead) {
        memset(u, 0, sizeof(*u)); /* its buffer went with the program */
        return;
    }
    if (u->open) {
        /* The close button: the program is told, and the window is no
         * longer one it can draw in. */
        u->open = 0;
        const uwin_event_t e = { .type = UWE_CLOSE, .time_ns = timer_now_ns() };
        push(u, &e);
    }
}

/* -- requests, carried out on the desktop's task --------------------------------------------- */

void uwin_request(void *ptr)
{
    uwin_t *u = ptr;
    if (!u->used) {
        return;
    }
    const int want = u->want;
    u->want        = 0;
    if ((want & WANT_OPEN) && u->win == NULL && !u->dead) {
        window_t *w = gui_open_new(&u->app);
        if (w == NULL) {
            u->refused = 1;
        } else {
            w->priv = u;
            u->cw   = w->content->w < u->bw ? w->content->w : u->bw;
            u->ch   = w->content->h < u->bh ? w->content->h : u->bh;
            canvas_t c = canvas_of(w->content);
            gfx_fill(&c, 0, 0, w->content->w, w->content->h, GFX_RGB(0x101114));
            gui_set_title(w, u->title);
            sched_preempt_disable();
            u->win = w;
            sched_preempt_enable();
        }
    }
    if ((want & WANT_TITLE) && u->win != NULL) {
        gui_set_title(u->win, u->title);
    }
    if ((want & WANT_CLOSE) && u->win != NULL) {
        gui_close(u->win);
    }
    sched_wake_all(&u->wq);
}

static void ask(uwin_t *u, int what)
{
    sched_preempt_disable();
    u->want |= what;
    sched_preempt_enable();
    gui_request_ptr(GUI_REQ_USERWIN, u);
}

/* -- the buffer ------------------------------------------------------------------------------ */

static int make_buffer(uwin_t *u)
{
    u->bw = scr_w;
    u->bh = scr_h;
    const uint64_t bytes = (uint64_t)u->bw * (uint64_t)u->bh * 4;
    u->pages             = (bytes + 4095) / 4096;
    u->block             = kmalloc(u->pages * 4096 + 4096);
    if (u->block == NULL) {
        return 0;
    }
    u->px = (uint32_t *)(((uintptr_t)u->block + 4095) & ~(uintptr_t)4095);
    memset(u->px, 0, u->pages * 4096);
    const uint64_t at = UW_BASE + (uint64_t)u->slot * UW_SPAN;
    for (uint64_t i = 0; i < u->pages; i++) {
        const uint64_t phys = vmm_translate((uint64_t)(uintptr_t)u->px + i * 4096);
        if (phys == 0 || vmm_space_map(u->space, at + i * 4096, phys & ~4095ULL, VMM_WRITE | VMM_USER) != 0) {
            for (uint64_t k = 0; k < i; k++) {
                vmm_space_unmap(u->space, at + k * 4096);
            }
            kfree(u->block);
            u->block = NULL;
            return 0;
        }
    }
    return 1;
}

static void drop_buffer(uwin_t *u)
{
    if (u->block == NULL) {
        return;
    }
    /* Out of the program's tables first: vmm_space_free() would otherwise
     * give these pages back as the program's, and kfree() as the heap's. */
    const uint64_t at = UW_BASE + (uint64_t)u->slot * UW_SPAN;
    for (uint64_t i = 0; i < u->pages; i++) {
        vmm_space_unmap(u->space, at + i * 4096);
    }
    kfree(u->block);
    u->block = NULL;
    u->px    = NULL;
}

/* -- the program's side ---------------------------------------------------------------------- */

static int icon_for(const char *path)
{
    if (path[0] == '\0') {
        return ICON_APP;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return ICON_APP;
    }
    const char *why;
    surface_t  *s = png_decode((const uint8_t *)data, len, &why);
    kfree(data);
    if (s == NULL) {
        return ICON_APP;
    }
    const int id = icon_register(path, s);
    return id > 0 ? id : ICON_APP;
}

int uwin_open(int pid, uint64_t space, uwin_spec_t *spec)
{
    if (!gui_active()) {
        return -19; /* ENODEV: no desktop to open it on */
    }
    spec->title[sizeof(spec->title) - 1] = '\0';
    spec->icon[sizeof(spec->icon) - 1]   = '\0';

    /* A window this program closed keeps its buffer for the next. */
    uwin_t *u = NULL;
    sched_preempt_disable();
    int used = 0;
    for (int i = 0; i < UW_MAX; i++) {
        if (wins[i].used && !wins[i].dead && wins[i].pid == pid) {
            used |= 1 << wins[i].slot;
            if (u == NULL && !wins[i].open && wins[i].win == NULL) {
                u = &wins[i];
            }
        }
    }
    int fresh = 0;
    if (u == NULL) {
        int slot = 0;
        while (slot < UW_PER_PROC && (used >> slot & 1)) {
            slot++;
        }
        for (int i = 0; i < UW_MAX && u == NULL && slot < UW_PER_PROC; i++) {
            if (!wins[i].used) {
                u = &wins[i];
                memset(u, 0, sizeof(*u));
                u->used  = 1;
                u->pid   = pid;
                u->slot  = slot;
                u->space = space;
                fresh    = 1;
            }
        }
    }
    if (u != NULL) {
        u->open = 1; /* claimed, before anyone else can look */
    }
    sched_preempt_enable();
    if (u == NULL) {
        return -24; /* EMFILE: four windows, or sixteen in all */
    }
    if (fresh && !make_buffer(u)) {
        u->used = 0;
        return -12;
    }

    ksnprintf(u->title, sizeof(u->title), "%s", spec->title[0] != '\0' ? spec->title : "Program");
    ksnprintf(u->name, sizeof(u->name), "%s", u->title);
    const int resizable = (spec->flags & UWIN_RESIZABLE) != 0;
    int       w = spec->w, h = spec->h;
    w           = w < 120 ? 120 : w > u->bw ? u->bw : w;
    h           = h < 80 ? 80 : h > u->bh - TITLE_H ? u->bh - TITLE_H : h;
    u->app      = (app_t){
             .name = u->name, .icon = icon_for(spec->icon), .w = w, .h = h, .min_w = resizable ? 160 : w,
             .min_h = resizable ? 100 : h, .flags = (resizable ? 0 : APP_FIXED) | APP_MULTI,
             .event = w_event, .key_raw = w_key, .resized = w_resized, .close = w_close,
    };
    u->head = u->tail = 0;
    u->refused        = 0;
    ask(u, WANT_OPEN);

    const uint64_t until = timer_ticks() + timer_ms_to_ticks(3000);
    const uint64_t f     = irq_save();
    while (u->win == NULL && !u->refused && timer_ticks() < until) {
        sched_wait(&u->wq, timer_ms_to_ticks(50) + 1);
    }
    irq_restore(f);
    if (u->win == NULL) {
        u->open = 0;
        return -12;
    }
    spec->pixels = UW_BASE + (uint64_t)u->slot * UW_SPAN;
    spec->stride = u->bw;
    spec->max_w  = u->bw;
    spec->max_h  = u->bh;
    spec->w      = u->cw;
    spec->h      = u->ch;
    return u->slot + 1;
}

int uwin_present(int pid, int handle, uint32_t xy, uint32_t wh)
{
    uwin_t *u = find(pid, handle);
    if (u == NULL || !u->open) {
        return -9;
    }
    int x = (int)(xy & 0xFFFF), y = (int)(xy >> 16), w = (int)(wh & 0xFFFF), h = (int)(wh >> 16);
    if (w == 0 || h == 0) {
        x = 0, y = 0, w = u->cw, h = u->ch;
    }
    const rect_t r = rect_intersect(rect_make(x, y, w, h), rect_make(0, 0, u->cw, u->ch));
    if (rect_empty(r)) {
        return 0;
    }
    for (int row = r.y; row < r.y + r.h; row += ROWS) {
        const int n = row + ROWS < r.y + r.h ? ROWS : r.y + r.h - row;
        sched_preempt_disable();
        window_t *win = u->win;
        if (win == NULL) {
            sched_preempt_enable();
            return -9; /* closed while it was being shown */
        }
        surface_t *dst = win->content;
        const int  cw  = r.x + r.w <= dst->w ? r.w : dst->w - r.x;
        for (int k = 0; k < n && row + k < dst->h; k++) {
            const uint32_t *s = u->px + (size_t)(row + k) * (size_t)u->bw + r.x;
            uint32_t       *d = dst->px + (size_t)(row + k) * (size_t)dst->stride + r.x;
            for (int i = 0; i < cw; i++) {
                d[i] = s[i] | 0xFF000000u; /* the program's alpha is not the compositor's */
            }
        }
        sched_preempt_enable();
    }
    sched_preempt_disable();
    if (u->win != NULL) {
        gui_damage_content(u->win, r);
    }
    sched_preempt_enable();
    return 0;
}

int uwin_event(int pid, int handle, uwin_event_t *out, uint64_t timeout_ms, volatile int *kill)
{
    uwin_t *u = find(pid, handle);
    if (u == NULL) {
        return -9;
    }
    const uint64_t until = timer_ticks() + timer_ms_to_ticks(timeout_ms);
    for (;;) {
        const uint64_t f = irq_save();
        if (u->head != u->tail) {
            *out    = u->ring[u->head];
            u->head = (u->head + 1) % UW_EVENTS;
            irq_restore(f);
            return 1;
        }
        const uint64_t now = timer_ticks();
        if (now >= until || (kill != NULL && *kill)) {
            irq_restore(f);
            return 0;
        }
        const uint64_t left = until - now;
        sched_wait(&u->wq, left < 20 ? left : 20);
        irq_restore(f);
    }
}

int64_t uwin_ctl(int pid, int handle, int op, uint64_t arg, const char *title)
{
    if (op == UCTL_MODS) {
        return input_modifiers();
    }
    if (op == UCTL_KEY_DOWN) {
        return input_key_down((uint16_t)arg);
    }
    uwin_t *u = find(pid, handle);
    if (u == NULL) {
        return -9;
    }
    switch (op) {
    case UCTL_CLOSE:
        if (!u->open) {
            return 0;
        }
        u->open = 0;
        ask(u, WANT_CLOSE);
        return 0;
    case UCTL_TITLE:
        ksnprintf(u->title, sizeof(u->title), "%s", title != NULL ? title : "");
        ask(u, WANT_TITLE);
        return 0;
    case UCTL_SIZE: return (int64_t)u->cw | (int64_t)u->ch << 16;
    case UCTL_FOCUSED: return u->win != NULL && gui_focused(u->win);
    default: return -22;
    }
}

int uwin_text(int pid, const uwin_text_t *t, const char *text)
{
    uwin_t *u = find(pid, t->handle);
    if (u == NULL) {
        return -9;
    }
    face_t   *face = t->face == 1 ? face_bold : t->face == 2 ? face_light : face_regular;
    const int size = t->size < 6 ? 6 : t->size > 200 ? 200 : t->size;
    if (t->flags & UTEXT_MEASURE) {
        return text_width(face, size, text);
    }
    surface_t s = { .px = u->px, .w = u->cw, .h = u->ch, .stride = u->bw };
    canvas_t  c = canvas_of(&s);
    return text_draw_ex(&c, face, size, t->x, t->y, GFX_RGB(t->color & 0xFFFFFF), text, 0, t->max_w);
}

void uwin_exit(int pid, uint64_t space)
{
    (void)space;
    for (int i = 0; i < UW_MAX; i++) {
        uwin_t *u = &wins[i];
        if (!u->used || u->dead || u->pid != pid) {
            continue;
        }
        drop_buffer(u);
        sched_preempt_disable();
        u->dead = 1;
        u->open = 0;
        const int has_window = u->win != NULL;
        sched_preempt_enable();
        if (has_window) {
            ask(u, WANT_CLOSE); /* and w_close() lets the entry go */
        } else {
            memset(u, 0, sizeof(*u));
        }
    }
}
