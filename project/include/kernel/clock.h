/* The clock: calibrated time and the periodic tick (research document,
 * roadmap step 3 and feature 4 steps 1-2).
 *
 * Three hardware clocks are involved, each for what it is good at:
 *
 *   HPET (or PIT)   known frequency, slow to read  -> the ruler
 *   TSC             unknown frequency, one instruction to read -> timestamps
 *   LAPIC timer     unknown frequency, can interrupt -> the tick
 *
 * clock_init() measures the second and third against the first: it opens a
 * 10 ms window on the reference, counts how far the TSC and the LAPIC timer
 * moved inside it, and does that five times. The median of the five is used,
 * because a single window can land on a moment when something else - on
 * QEMU, the host - stole time, and the spread of the five is logged as a
 * measure of how far the result can be trusted.
 *
 * clock_start() then programs the LAPIC timer to fire CLOCK_HZ times a second.
 * Each tick is timestamped with the TSC on entry, and the interval since the
 * previous tick is compared with the nominal one: that difference is the
 * tick jitter the whole project is about, recorded in stat_tick_error.
 */
#ifndef NYRF_CLOCK_H
#define NYRF_CLOCK_H

#include <kernel/rtc.h>

#include <stdint.h>

/* 1 kHz: a 1 ms tick. Fine enough that sleeping tasks wake within a
 * millisecond of their deadline, coarse enough that the tick handler is a
 * negligible fraction of each period. */
#define CLOCK_HZ 1000

#define CLOCK_CALIBRATION_SAMPLES 5
#define CLOCK_CALIBRATION_MS      10

/* Everything calibration produced, for the log and the shell's `clock`. */
typedef struct {
    const char *source;         /* "HPET" or "PIT" */
    uint64_t    source_hz;      /* the reference's own frequency */

    uint64_t    tsc_hz;         /* median of the samples */
    uint64_t    tsc_min_hz;
    uint64_t    tsc_max_hz;

    uint64_t    lapic_hz;       /* timer clocks per second, after the divider */
    uint64_t    lapic_min_hz;
    uint64_t    lapic_max_hz;

    uint32_t    lapic_count;    /* initial count per tick */
    uint64_t    tick_cycles;    /* nominal TSC cycles per tick */

    rtc_time_t  boot_rtc;       /* wall clock when clock_init() ran */
} clock_info_t;

/* Finds a reference, calibrates the TSC and LAPIC timer, reads the RTC.
 * Needs ACPI and the local APIC up. Runs with interrupts off and polls. */
void clock_init(void);

/* Starts the periodic tick and claims IDT_VECTOR_TIMER. Interrupts are still
 * off when this returns; the first tick is taken once they are enabled. */
void clock_start(void);

const clock_info_t *clock_info(void);

/* Ticks since clock_start(). The scheduler's notion of time: a timeline,
 * which follows the TSC across interrupts that never arrived, so it can
 * advance by more than one at a tick. */
uint64_t clock_ticks(void);

/* Timer interrupts actually taken, and how many ticks the timeline skipped
 * over to catch up with the TSC. On real hardware the second is zero. */
uint64_t clock_delivered_ticks(void);
uint64_t clock_caught_up_ticks(void);

/* Nanoseconds since clock_init(), from the TSC: much finer than a tick. */
uint64_t clock_now_ns(void);

/* TSC cycles to nanoseconds, without a division: the ratio is computed once,
 * as a 32.32 fixed-point multiplier, at calibration. */
uint64_t clock_cycles_to_ns(uint64_t cycles);

/* A raw TSC reading as nanoseconds since clock_init(). */
uint64_t clock_tsc_to_ns(uint64_t tsc);

/* Milliseconds to whole ticks, rounded up. Note what that does not promise:
 * sleeping that many ticks ends on a tick boundary, and part of the current
 * period is already gone, so the sleep can come out up to one period short.
 * Add one tick for "at least this long" - see sched_sleep_ticks(). */
uint64_t clock_ms_to_ticks(uint64_t ms);

/* The tick count and the TSC at the most recent tick's entry, read together
 * with interrupts off so they describe the same tick. */
void clock_tick_snapshot(uint64_t *ticks, uint64_t *tick_tsc);

/* Boot RTC plus uptime. */
void clock_walltime(rtc_time_t *out);

/* The reference counter itself, so a long measurement can be checked against
 * it end to end: the calibration used 10 ms windows, and a calibration error
 * only shows clearly over seconds. Both return 0 when the reference is the
 * PIT, which cannot be read as a free-running counter. */
uint64_t clock_reference_now(void);
uint64_t clock_reference_ns(uint64_t start, uint64_t end);

/* Called by irq_dispatch() with the cycles one timer interrupt took. */
void clock_note_tick_isr(uint64_t cycles);

/* Ticks that never arrived, estimated from interval lengths: an interval of
 * about n nominal periods counts n - 1. Exact when ticks are punctual; under
 * heavy jitter it over-counts, since a late tick followed by an early one
 * looks like a gap. On real hardware it stays at zero unless interrupts were
 * disabled for over a millisecond; under emulation it also counts host
 * stalls. */
uint64_t clock_missed_ticks(void);

/* A tick whose interval missed the nominal by more than the threshold (10% of
 * a period) is logged with its time (research document, feature 4 step 7). */
typedef struct {
    uint64_t tick;
    uint64_t tsc;
    uint64_t interval;   /* cycles since the previous tick */
} clock_anomaly_t;

#define CLOCK_ANOMALY_LOG 16

/* Copies out up to `max` of the most recent anomalies, oldest first, and
 * returns how many were copied; *total is how many have occurred. */
unsigned clock_anomalies(clock_anomaly_t *out, unsigned max, uint64_t *total);
uint64_t clock_anomaly_threshold(void);

/* The worst tick error since the last call, in cycles, and starts a new
 * window: what the status bar shows each second, so it reports how the tick
 * is doing now rather than the worst it has ever done. */
uint64_t clock_take_window_max(void);

/* Forgets missed ticks and anomalies, together with stats_reset_all(). */
void clock_reset_counters(void);

#endif /* NYRF_CLOCK_H */
