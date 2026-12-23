/* The serial background writer. See include/kernel/serial.h.
 *
 * Writers copy their bytes into a ring and return at once; a task drains the
 * ring into the UART, a FIFO's worth at a time, sleeping a tick whenever the
 * FIFO is full. The shell therefore never waits for the serial line - `help`
 * draws on screen as fast as the framebuffer allows, and its serial copy
 * follows a moment later.
 *
 * The writer runs at priority 15: below the shell, so typing always wins,
 * but above the background load `spin` creates, so the serial copy keeps up
 * even under a CPU hog - which tools/check.py depends on. */

#include <kernel/serial.h>
#include <kernel/cpu.h>
#include <kernel/sched.h>
#include <kernel/string.h>

#define TX_SIZE 65536
#define TX_MASK (TX_SIZE - 1)
#define PRIO_SERIAL 15

static char              ring[TX_SIZE];
static volatile uint32_t head; /* written by producers, under irq_save */
static volatile uint32_t tail; /* written by the writer task */
static waitq_t           writer_wait;
static int               started;
static uint64_t          dropped;

/* Called through the sink, from any task - and occasionally from an
 * interrupt handler logging something unusual. Producers in task and
 * interrupt context could otherwise interleave, so each copy runs with
 * interrupts off; when the ring is full, a task waits for room, and an
 * interrupt handler, which cannot wait, drops what does not fit. */
/* At most this much is copied per interrupts-off section. Copying a whole
 * write at once, byte by byte, was the longest interrupts-off section in
 * the kernel: 1.9 us for a screenful of help. */
#define TX_CHUNK 64

static void tx_push(const char *s, size_t n)
{
    size_t done = 0;
    while (done < n) {
        const uint64_t flags = irq_save();
        const size_t   room  = TX_SIZE - (head - tail);
        size_t         take  = n - done;
        take                 = take < room ? take : room;
        take                 = take < TX_CHUNK ? take : TX_CHUNK;
        const size_t at      = head & TX_MASK;
        const size_t first   = take < TX_SIZE - at ? take : TX_SIZE - at;
        memcpy(ring + at, s + done, first);
        memcpy(ring, s + done + first, take - first);
        head += (uint32_t)take;
        done += take;
        irq_restore(flags);

        if (take == 0) {
            sched_wake_all(&writer_wait); /* full: the writer must drain it */
            if (!(flags & RFLAGS_IF) || !sched_running()) {
                dropped += n - done;
                return;
            }
            sched_sleep_ticks(1);
        }
    }
    sched_wake_all(&writer_wait);
}

static void writer_main(void *arg)
{
    (void)arg;
    int pending_lf = 0; /* a \n whose \r has gone out but it has not */

    for (;;) {
        const uint64_t flags = irq_save();
        while (head == tail && !pending_lf) {
            sched_wait(&writer_wait, 0);
        }
        irq_restore(flags);

        int room = serial_tx_room();
        if (room == 0) {
            sched_sleep_ticks(1);
            continue;
        }
        while (room > 0 && (pending_lf || tail != head)) {
            if (pending_lf) {
                serial_tx_byte('\n');
                pending_lf = 0;
            } else {
                const char c = ring[tail & TX_MASK];
                tail++;
                if (c == '\n') {
                    serial_tx_byte('\r');
                    pending_lf = 1;
                } else {
                    serial_tx_byte((uint8_t)c);
                }
            }
            room--;
        }
    }
}

void serial_tx_start(void)
{
    if (started) {
        return;
    }
    if (sched_spawn("serial", PRIO_SERIAL, writer_main, NULL) < 0) {
        return; /* no slot: stay direct */
    }
    started = 1;
    serial_set_sink(tx_push);
}

void serial_panic(void)
{
    serial_set_sink(NULL);
    while (tail != head) {
        const char c = ring[tail & TX_MASK];
        tail++;
        serial_write_direct(&c, 1);
    }
}

uint64_t serial_tx_dropped(void)
{
    return dropped;
}
