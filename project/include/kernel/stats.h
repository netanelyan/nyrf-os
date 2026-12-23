/* The measurements beyond the tick's own (timer.h has those): what the shell
 * shows in stats, top and bench, and what tools/check.py judges.
 *
 *   rt latency     the tick that made the periodic task `rt` ready, to its
 *                  first instruction after waking
 *   rt period      one of its wake-ups to the next, minus the period
 *   input latency  the keyboard or serial interrupt, to the shell taking
 *                  the key
 *
 * and two maxima that bound how late the kernel itself can make a tick,
 * whatever runs on it: the longest interrupts-off section in task code
 * (cpu.h measures every one), and the longest interrupt handler of any
 * vector (interrupt_dispatch() times every one). A tick can be held back by
 * at most one of each; tick error beyond their sum came from outside.
 *
 * All in TSC cycles, histograms from histogram.h.
 */
#ifndef NYRF_STATS_H
#define NYRF_STATS_H

#include <kernel/histogram.h>

#include <stdint.h>

extern histogram_t stat_rt_latency;
extern histogram_t stat_rt_period;
extern histogram_t stat_input_latency;

/* A copy of a histogram an interrupt handler writes, taken with interrupts
 * closed so it is consistent. */
void hist_snapshot(histogram_t *dst, const histogram_t *src);

uint64_t stats_irqoff_max(void);
uint64_t stats_irq_max(void);
void     stats_note_irq(uint64_t cycles); /* from interrupt_dispatch() */

/* Empties all of these and the tick's statistics (timer_stats_reset()), so
 * that what is shown next covers a stretch of time of one's choosing. */
void stats_reset_all(void);

#endif /* NYRF_STATS_H */
