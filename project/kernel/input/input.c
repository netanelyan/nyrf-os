/* The input queue. See include/kernel/input.h. */

#include <kernel/input.h>
#include <kernel/cpu.h>
#include <kernel/sched.h>

/* A power of two, so the index wrap is a mask. 256 events is several seconds
 * of the fastest typing, or one pasted line of a few hundred characters. */
#define QUEUE_SIZE 256
#define QUEUE_MASK (QUEUE_SIZE - 1)

static input_event_t queue[QUEUE_SIZE];

/* head is written only by producers (interrupt context), tail only by the
 * consumer; each side reads the other's. Free-running counters - the
 * difference is the fill level, and wrap at 2^32 is harmless because only
 * the difference is ever used. */
static volatile uint32_t head;
static volatile uint32_t tail;
static uint64_t          dropped;

static waitq_t readers;

/* One bit per key code: the held-down state. Rounded up: KEY_MAX / 64 alone
 * covers only codes 0-255, and key_state[4] - what every key above 0xFF
 * indexes - was then the head and tail just below, so an arrow key moved
 * the queue's head and a key release could run it backwards. */
static uint64_t key_state[(KEY_MAX + 63) / 64];
_Static_assert(sizeof(key_state) * 8 >= KEY_MAX, "key_state must cover every key code");

void input_push(uint16_t key, int pressed, uint8_t source, uint64_t tsc)
{
    if (key < KEY_MAX) {
        if (pressed) {
            key_state[key / 64] |= 1ULL << (key % 64);
        } else {
            key_state[key / 64] &= ~(1ULL << (key % 64));
        }
    }

    if (head - tail >= QUEUE_SIZE) {
        dropped++;
        return;
    }
    queue[head & QUEUE_MASK] = (input_event_t){
        .key = key, .pressed = (uint8_t)(pressed != 0), .source = source, .tsc = tsc,
    };
    head++;

    sched_wake_all(&readers);
}

void input_push_mouse(int x, int y, uint8_t buttons, int wheel, uint64_t tsc)
{
    /* Called from interrupt context, so the consumer - which reads under
     * irq_save() - cannot be halfway through the event being replaced. */
    if (wheel == 0 && head != tail) {
        input_event_t *last = &queue[(head - 1) & QUEUE_MASK];
        if (last->key == KEY_MOUSE && last->pressed == buttons && MOUSE_WHEEL(last->data) == 0) {
            last->data = MOUSE_PACK(x, y, 0);
            last->tsc  = tsc;
            return;
        }
    }
    if (head - tail >= QUEUE_SIZE) {
        dropped++;
        return;
    }
    queue[head & QUEUE_MASK] = (input_event_t){
        .key = KEY_MOUSE, .pressed = buttons, .source = INPUT_SOURCE_MOUSE,
        .data = MOUSE_PACK(x, y, wheel), .tsc = tsc,
    };
    head++;
    sched_wake_all(&readers);
}

int input_read(input_event_t *ev, uint64_t timeout_ticks)
{
    const uint64_t flags = irq_save();

    /* Check and block under one irq_save(): a producer that fires after the
     * emptiness check but before the task is on the wait queue would
     * otherwise wake nobody, and the event would sit unread until the next
     * one. See sched_wait(). */
    if (head == tail && timeout_ticks != 0) {
        sched_wait(&readers, timeout_ticks);
    }

    int got = 0;
    if (head != tail) {
        *ev = queue[tail & QUEUE_MASK];
        tail++;
        got = 1;
    }

    irq_restore(flags);
    return got;
}

int input_key_down(uint16_t key)
{
    return key < KEY_MAX && (key_state[key / 64] >> (key % 64)) & 1;
}

uint64_t input_dropped(void)
{
    return dropped;
}
