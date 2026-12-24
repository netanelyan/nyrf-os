/* The input queue. See include/kernel/input.h. */

#include <kernel/input.h>
#include <kernel/cpu.h>
#include <kernel/heap.h>
#include <kernel/sched.h>

/* A power of two, so the index wrap is a mask. 256 events is several seconds
 * of the fastest typing, or one pasted line of a few hundred characters. */
#define QUEUE_SIZE 256
#define QUEUE_MASK (QUEUE_SIZE - 1)

/* A ring with its readers. head is written only by producers, tail only by
 * the consumer; each side reads the other's. Free-running counters - the
 * difference is the fill level, and wrap at 2^32 is harmless because only
 * the difference is ever used. Producers are interrupt handlers, or a task
 * with interrupts closed (input_forward), so they never interleave. */
struct input_queue {
    input_event_t     ev[QUEUE_SIZE];
    volatile uint32_t head;
    volatile uint32_t tail;
    waitq_t           readers;
    volatile int     *fg_kill; /* the program in front on this terminal: Ctrl+C sets it */
};
typedef struct input_queue ring_t;

/* The shell's, and the desktop's while it routes the devices. */
static ring_t        shell_q, gui_q;
static volatile int  routed;
static uint64_t      dropped;
static volatile uint8_t mods;

/* One bit per key code: the held-down state. Rounded up: KEY_MAX / 64 alone
 * would leave the codes above the last whole word uncovered. */
static uint64_t key_state[(KEY_MAX + 63) / 64];
_Static_assert(sizeof(key_state) * 8 >= KEY_MAX, "key_state must cover every key code");

static void put(ring_t *q, const input_event_t *e)
{
    /* Motion with the same buttons as an event still waiting replaces it
     * rather than queueing behind it: a pointer moved fast would otherwise
     * fill the queue with positions nobody will look at, and push
     * keystrokes out. A wake-up already waiting is enough of one. */
    if (q->head != q->tail) {
        input_event_t *last = &q->ev[(q->head - 1) & QUEUE_MASK];
        if (e->key == KEY_MOUSE && MOUSE_WHEEL(e->data) == 0 && last->key == KEY_MOUSE &&
            last->pressed == e->pressed && MOUSE_WHEEL(last->data) == 0 && MOUSE_HWHEEL(e->pressed) == 0) {
            last->data = e->data;
            last->tsc  = e->tsc;
            return;
        }
        if (e->key == KEY_WAKE && last->key == KEY_WAKE) {
            return;
        }
    }
    if (e->pressed && e->key == 0x03 && q->fg_kill != NULL) {
        /* As a terminal's interrupt: the program ends, and the key is used
         * up - left in the queue, the shell would read it next and print a
         * second ^C. Reads in progress see the flag within 50 ms. */
        *q->fg_kill = 1;
        sched_wake_all(&q->readers);
        return;
    }
    if (q->head - q->tail >= QUEUE_SIZE) {
        dropped++;
        return;
    }
    q->ev[q->head & QUEUE_MASK] = *e;
    q->head++;
    sched_wake_all(&q->readers);
}



static int take(ring_t *q, input_event_t *ev, uint64_t timeout_ticks)
{
    const uint64_t flags = irq_save();

    /* Check and block under one irq_save(): a producer that fires after the
     * emptiness check but before the task is on the wait queue would
     * otherwise wake nobody, and the event would sit unread until the next
     * one. See sched_wait(). */
    if (q->head == q->tail && timeout_ticks != 0) {
        sched_wait(&q->readers, timeout_ticks);
    }

    int got = 0;
    if (q->head != q->tail) {
        *ev = q->ev[q->tail & QUEUE_MASK];
        q->tail++;
        got = 1;
    }

    irq_restore(flags);
    return got;
}

void input_push(uint16_t key, int pressed, uint8_t source, uint64_t tsc)
{
    input_push_flags(key, pressed, source, tsc, 0);
}

void input_push_flags(uint16_t key, int pressed, uint8_t source, uint64_t tsc, uint8_t flags)
{
    if (key < KEY_MAX) {
        if (pressed) {
            key_state[key / 64] |= 1ULL << (key % 64);
        } else {
            key_state[key / 64] &= ~(1ULL << (key % 64));
        }
    }
    const input_event_t e = {
        .key = key, .pressed = (uint8_t)(pressed != 0), .source = source,
        .data = source == INPUT_SOURCE_KEYBOARD ? (uint32_t)(mods | flags) : 0, .tsc = tsc,
    };
    put(routed && source != INPUT_SOURCE_SERIAL ? &gui_q : &shell_q, &e);
}

/* Where the last pointer event put the pointer, whichever device sent it:
 * a device that reports movement, like a touchpad, carries on from there
 * instead of from a place of its own. */
static volatile int last_x = -1, last_y = -1;

void input_mouse_position(int *x, int *y)
{
    *x = last_x;
    *y = last_y;
}

void input_push_mouse(int x, int y, uint8_t buttons, int wheel, uint64_t tsc)
{
    input_push_mouse_wheels(x, y, buttons, wheel, 0, tsc);
}

void input_push_mouse_wheels(int x, int y, uint8_t buttons, int wheel, int hwheel, uint64_t tsc)
{
    last_x = x;
    last_y = y;
    hwheel = routed ? (hwheel < -8 ? -8 : hwheel > 7 ? 7 : hwheel) : 0; /* the shell knows no sideways */
    const input_event_t e = {
        .key = KEY_MOUSE, .pressed = (uint8_t)(MOUSE_BUTTONS(buttons) | (uint8_t)((hwheel & 0xF) << 4)),
        .source = INPUT_SOURCE_MOUSE, .data = MOUSE_PACK(x, y, wheel), .tsc = tsc,
    };
    put(routed ? &gui_q : &shell_q, &e);
}

/* The calling task's queue: its shell's (task-local, sched.h), or the
 * primary shell's. */
static ring_t *own_queue(void)
{
    ring_t *q = sched_tls[SCHED_TLS_INPUT];
    return q != NULL ? q : &shell_q;
}

int input_read(input_event_t *ev, uint64_t timeout_ticks)
{
    return take(own_queue(), ev, timeout_ticks);
}

input_queue_t *input_queue_new(void)
{
    return kzalloc(sizeof(ring_t));
}

void input_queue_free(input_queue_t *q)
{
    if (q != NULL && q != &shell_q) {
        kfree(q);
    }
}

input_queue_t *input_primary_queue(void)
{
    return &shell_q;
}

void input_bind_queue(input_queue_t *q)
{
    sched_tls[SCHED_TLS_INPUT] = q;
}

void input_forward_to(input_queue_t *q, const input_event_t *ev)
{
    const uint64_t flags = irq_save();
    put(q != NULL ? q : &shell_q, ev);
    irq_restore(flags);
}

int input_gui_read(input_event_t *ev, uint64_t timeout_ticks)
{
    return take(&gui_q, ev, timeout_ticks);
}

void input_forward(const input_event_t *ev)
{
    const uint64_t flags = irq_save();
    put(&shell_q, ev);
    irq_restore(flags);
}

void input_gui_wake(void)
{
    const input_event_t e = { .key = KEY_WAKE, .source = INPUT_SOURCE_KEYBOARD, .tsc = rdtsc() };
    const uint64_t      flags = irq_save();
    put(&gui_q, &e);
    irq_restore(flags);
}

void input_set_routed(int on)
{
    routed = on;
}

int input_routed(void)
{
    return routed;
}

uint8_t input_modifiers(void)
{
    return mods;
}

void input_set_modifier(uint8_t mod, int down)
{
    mods = down ? (uint8_t)(mods | mod) : (uint8_t)(mods & ~mod);
}

int input_key_down(uint16_t key)
{
    return key < KEY_MAX && (key_state[key / 64] >> (key % 64)) & 1;
}

uint64_t input_dropped(void)
{
    return dropped;
}

void input_set_foreground(volatile int *kill_flag)
{
    own_queue()->fg_kill = kill_flag;
}
