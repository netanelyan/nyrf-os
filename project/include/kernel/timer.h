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

#include <kernel/histogram.h>
#include <kernel/rtc.h>

#include <stdint.h>

/* 1 ms per tick. Sixteen of them per frame at 60 frames a second, which is
 * fine enough to place a frame and coarse enough that the handler's own cost
 * stays far below one percent. */
#define TIMER_HZ        1000
#define TIMER_PERIOD_NS (1000000000ULL / TIMER_HZ)

/* A tick this far from where it should be is counted as late: 10% of the
 * period. */
#define TIMER_LATE_NS   (TIMER_PERIOD_NS / 10)

/* The calibration: this many windows of this many milliseconds against the
 * reference, the median taken. */
#define TIMER_CALIBRATION_RUNS 5 /* odd, so that there is a middle one */
#define TIMER_CALIBRATION_MS   10

/* Calibrates the Local APIC timer and the TSC against the HPET - or, on a
 * machine without one, against the PIT - then reads the RTC and starts the
 * tick. Interrupts are enabled when it returns, for the first time since
 * _start and from then on. Requires hpet_init() (whether or not it found
 * one) and lapic_init(). */
void timer_init(void);

/* Ticks since timer_init(): a timeline, which keeps step with real time. If
 * interrupts are closed for more than a whole period, or a virtual machine is
 * not scheduled in time, two ticks merge into one; the handler sees exactly
 * how many were lost and counts them too, so a sleep or a period ends on
 * time. It can therefore advance by more than one at a time. */
uint64_t timer_ticks(void);

/* The interrupts actually taken, and the lost ticks the timeline was moved
 * on by. delivered + caught up = ticks. On real hardware nothing is caught
 * up; under emulation, a lot can be. timer_lost_ticks() is caught up since
 * the last timer_stats_reset(). */
uint64_t timer_delivered_ticks(void);
uint64_t timer_caught_up_ticks(void);
uint64_t timer_lost_ticks(void);

/* Ticks more than TIMER_LATE_NS off since the last timer_stats_reset(). */
uint64_t timer_late_ticks(void);

/* The worst jitter, in cycles, since the previous call: what the status bar
 * shows for the last second. */
uint64_t timer_take_window_max(void);

/* The tick statistics themselves, for the shell's stats and top: how far
 * each interval was from nominal, and how long the handler ran. Written by
 * the handler; copy them with hist_snapshot() (stats.h) before reading. */
const histogram_t *timer_jitter_histogram(void);
const histogram_t *timer_handler_histogram(void);

/* The latest tick and the TSC at its handler's start, read together. */
void timer_tick_snapshot(uint64_t *ticks, uint64_t *tick_tsc);

/* Nanoseconds since timer_init(), from the TSC: much finer than a tick. */
uint64_t timer_now_ns(void);

/* The ticks that cover at least ms milliseconds. */
uint64_t timer_ms_to_ticks(uint64_t ms);

/* What the calibration found, for `clock` and `fetch`. */
typedef struct {
    const char *source;         /* the ruler: "HPET" or "PIT" */
    uint64_t    source_hz;
    uint64_t    tsc_hz;         /* the median of the runs, and the extremes */
    uint64_t    tsc_min_hz;
    uint64_t    tsc_max_hz;
    uint64_t    lapic_hz;       /* APIC timer counts per second */
    uint64_t    lapic_min_hz;
    uint64_t    lapic_max_hz;
    uint32_t    lapic_count;    /* counts per tick */
    uint64_t    tick_cycles;    /* TSC cycles per tick */
    int         tsc_deadline;   /* each tick armed for an exact TSC time, not counted down */
    rtc_time_t  boot_rtc;       /* the wall clock when timer_init() ran */
} timer_info_t;

const timer_info_t *timer_info(void);

/* The wall clock: the RTC read once at timer_init(), plus the TSC since. */
void timer_walltime(rtc_time_t *out);

/* The same where the person is: UTC moved by the time zone, a fixed number
 * of minutes east (+) or west (-) - no daylight saving, which changes by
 * law and by year. Kept in ~/.config/timezone as "UTC+2" or "UTC-3:30".
 * What is shown uses it; file times and certificates stay in UTC. */
void timer_localtime(rtc_time_t *out);
void timer_set_zone(int minutes);
int  timer_zone(void);
int  timer_zone_parse(const char *s, int *minutes); /* 1 if s is a zone */
void timer_zone_name(int minutes, char *out, unsigned cap);
void timer_zone_load(void);                          /* from ~/.config/timezone, at boot */
int  timer_zone_save(void);

/* The same as seconds since 1970-01-01 UTC, for file times. 0 before
 * timer_init(). */
uint64_t timer_unix_time(void);
/* The wall clock set to t, seconds since 1970 (from NTP): the change made. */
int64_t timer_set_unix_time(uint64_t t);

/* The reference clock, for checking the calibration over a long stretch:
 * bench reads it at both ends. The HPET's whole counter; 0 and 0 ns without
 * an HPET. */
uint64_t timer_reference_now(void);
uint64_t timer_reference_ns(uint64_t start, uint64_t end);

/* The TSC value at which the latest tick's handler started, to measure how long
 * after its tick something else happened. */
uint64_t timer_tick_tsc(void);

/* Converts a difference of two rdtsc() values: one multiply and a shift,
 * cheap enough for anything but the handler itself. */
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
