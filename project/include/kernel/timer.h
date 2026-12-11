/* The tick - the kernel's one periodic interrupt, and the record of how
 * punctual it is.
 *
 * Roadmap step 5, and features 4 (its clock) and 7 (its measurements) of the
 * research document. Everything timed in nyrf OS hangs off this interrupt, so
 * the two belong together: the handler that counts ticks also writes down when
 * each one really arrived.
 *
 * Three clocks are involved, each for what it is good at:
 *
 *   HPET         knows its own frequency, slow to read. Used at boot only, to
 *                calibrate the other two.
 *   Local APIC   raises the interrupt. Inside the core, no bus involved.
 *   TSC          read at every measurement point. The cheapest and finest.
 */
#ifndef NYRF_TIMER_H
#define NYRF_TIMER_H

#include <stdint.h>

/* 1 ms per tick. Sixteen of them per frame at 60 frames a second, which is
 * fine enough to place a frame and coarse enough that the handler's own cost
 * stays far below one percent. */
#define TIMER_HZ        1000
#define TIMER_PERIOD_NS (1000000000ULL / TIMER_HZ)

/* A tick this far from where it should be is counted as late: 10% of the
 * period. */
#define TIMER_LATE_NS   (TIMER_PERIOD_NS / 10)

/* Calibrates the Local APIC timer and the TSC against the HPET, then starts
 * the tick. Interrupts are enabled when it returns, for the first time since
 * _start and from then on. Requires hpet_init() and lapic_init(). */
void timer_init(void);

/* Ticks since timer_init(), counting the ones that arrived. If interrupts are
 * closed for more than a whole period, or a virtual machine is not scheduled
 * in time, two ticks merge into one; the report says how many were lost. */
uint64_t timer_ticks(void);

/* The TSC value at which the latest tick's handler started, to measure how long
 * after its tick something else happened. */
uint64_t timer_tick_tsc(void);

/* Converts a difference of two rdtsc() values. Divides, so it is for reports
 * and not for the path being measured. */
uint64_t timer_cycles_to_ns(uint64_t cycles);

/* Empties the tick statistics, so that a report covers a chosen stretch of
 * time rather than everything since boot. */
void timer_stats_reset(void);

/* Prints min, median, p99 and max of the interval between ticks, of its
 * distance from the nominal 1 ms (the jitter), and of the handler itself.
 * label says what the machine was doing meanwhile. */
void timer_stats_report(const char *label);

/* One second of ticks checked against the HPET, and at the same time the
 * jitter of an otherwise idle kernel: the baseline everything later is
 * compared to. Halts if the tick runs at the wrong rate. */
void timer_self_test(void);

#endif /* NYRF_TIMER_H */
