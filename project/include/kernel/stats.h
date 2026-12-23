/* Latency histograms - the measurement layer (feature 7 of the research
 * document), in the minimal form the clock and the scheduler need.
 *
 * The project is judged on timing consistency, and an average says nothing
 * about consistency: a tick that is late by 2 ms once a second averages out
 * to almost nothing, and is still a visibly dropped frame. What matters is
 * the tail - p99 and above all the maximum - so every metric here is a
 * histogram, from which min, median, p99 and max can be read.
 *
 * Two design rules, both from section 7 of the document:
 *
 *   Recording is one bucket increment. No sample is stored, nothing is
 *   allocated, and nothing is divided. Storing every sample would create
 *   exactly the memory traffic that disturbs the thing being measured.
 *
 *   Values are raw TSC cycles. Conversion to nanoseconds happens only when a
 *   result is printed, so the interrupt path never pays for a division.
 *
 * The scale is fixed and log-linear: every power of two is split into eight
 * equal sub-buckets. Relative resolution is therefore constant - any value
 * is placed within 12.5% of itself - from single cycles up to 2^64, in 496
 * buckets (2 KiB) per histogram.
 */
#ifndef NYRF_STATS_H
#define NYRF_STATS_H

#include <stdint.h>

#define HIST_SUB_BITS 3
#define HIST_SUB      (1u << HIST_SUB_BITS)
#define HIST_BUCKETS  ((64 - HIST_SUB_BITS + 1) * HIST_SUB)

typedef struct {
    uint64_t count;
    uint64_t sum;
    uint64_t min;
    uint64_t max;
    uint32_t bucket[HIST_BUCKETS];
} histogram_t;

/* Adds one sample. Safe from any context, interrupt handlers included: it
 * runs with interrupts off for the dozen instructions it takes, so a task
 * and an interrupt can never interleave on one histogram. */
void hist_record(histogram_t *h, uint64_t value);

void hist_reset(histogram_t *h);

/* A consistent copy, taken with interrupts off, for printing at leisure. */
void hist_snapshot(histogram_t *dst, const histogram_t *src);

/* The value at or below which `permille`/1000 of the samples fall, as the
 * upper edge of the bucket that crosses it - so a slight overestimate, never
 * an underestimate - and clamped to the true maximum. 0 for no samples. */
uint64_t hist_percentile(const histogram_t *h, unsigned permille);

/* The metrics, defined in kernel/time/stats.c so that the shell can print all
 * of them and reset all of them without knowing who records each one.
 *
 *   tick_error    |actual interval - nominal| between consecutive ticks.
 *                 The jitter of the clock itself, as the CPU sees it.
 *   tick_isr      timer interrupt entry to exit, including the scheduler's
 *                 decision and, when it happens, the switch.
 *   rt_latency    a periodic task's wake-up: from the tick that made it ready
 *                 to its first instruction after sleeping.
 *   rt_period     |actual - intended| interval between two of its wake-ups:
 *                 what a frame loop running at that rate would feel.
 *   input_latency key or serial interrupt to the shell processing the event.
 */
extern histogram_t stat_tick_error;
extern histogram_t stat_tick_isr;
extern histogram_t stat_rt_latency;
extern histogram_t stat_rt_period;
extern histogram_t stat_input_latency;

/* Two maxima that together bound how late the kernel itself can make a tick,
 * whatever the hardware or the emulator underneath does:
 *
 *   longest interrupts-off section in task code (see irq_save() in cpu.h)
 *   longest interrupt handler, any vector, its switch included
 *
 * A tick can be held back by at most one of each. Tick error well beyond
 * their sum came from outside the kernel. In TSC cycles, like the rest. */
uint64_t stats_irqoff_max(void);
uint64_t stats_irq_max(void);
void     stats_note_irq(uint64_t cycles); /* from irq_dispatch() */

void stats_reset_all(void);

#endif /* NYRF_STATS_H */
