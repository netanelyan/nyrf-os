/* Calibration, the periodic tick, and its statistics. See
 * include/kernel/timer.h for which clock does what. */

#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/histogram.h>
#include <kernel/hpet.h>
#include <kernel/idt.h>
#include <kernel/lapic.h>
#include <kernel/sched.h>
#include <kernel/serial.h>

/* Long enough that the microsecond or so it takes to read the HPET is lost in
 * it, short enough that five of them do not show in the boot time. */
#define CALIBRATION_NS   10000000ULL
#define CALIBRATION_RUNS 5 /* odd, so that there is a middle one */

#define RATIO_SHIFT 20

static uint64_t tsc_hz;
static uint64_t apic_hz;

static volatile uint64_t ticks;

/* -- statistics --------------------------------------------------------------
 *
 * Written by the tick handler only. Everything is in TSC cycles and converted
 * when printed, because a division has no place in the handler. */
static histogram_t interval_hist; /* between consecutive handler entries      */
static histogram_t jitter_hist;   /* how far each interval was from nominal   */
static histogram_t handler_hist;  /* from the handler's first line to its last */
static uint64_t    period_cycles;
static uint64_t    late_cycles;
static uint64_t    last_tsc;      /* 0: the next tick has nothing to compare to */
static uint64_t    last_due;      /* when the last tick should have arrived     */
static uint64_t    tsc_per_apic;  /* TSC cycles per timer clock, << RATIO_SHIFT */
static uint64_t    late_count;
static uint64_t    lost_count;    /* ticks that never arrived, see the handler */
static uint64_t    worst_jitter;
static uint64_t    worst_tick;    /* when it happened */

static void timer_fatal(const char *why, uint64_t value)
{
    serial_printf("[time]  FATAL: %s (%u)\n", why, value);
    cpu_halt_forever();
}

/* -- calibration ------------------------------------------------------------ */

/* The middle value. Sorting five numbers by insertion is all this needs. */
static uint64_t median(uint64_t *v, int n)
{
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) {
            const uint64_t t = v[j];
            v[j]     = v[j - 1];
            v[j - 1] = t;
        }
    }
    return v[n / 2];
}

/* How far apart the runs were, in millionths of the result. v is sorted. */
static uint64_t spread_ppm(const uint64_t *v, int n)
{
    return (v[n - 1] - v[0]) * 1000000 / v[n / 2];
}

/* Both clocks are measured over the same stretch of HPET time. Several runs,
 * and the median rather than the mean: a single run can be interrupted from
 * outside - by firmware in system management mode, or by the host when the
 * machine is virtual - and one wild value would drag a mean along with it. */
static void calibrate(void)
{
    uint64_t apic[CALIBRATION_RUNS];
    uint64_t tsc[CALIBRATION_RUNS];

    for (int i = 0; i < CALIBRATION_RUNS; i++) {
        lapic_timer_count_start();

        /* Read in the same order at both ends, so that the time between the
         * reads is the same on each side and cancels out. */
        const uint32_t hpet_start = hpet_read();
        const uint32_t apic_start = lapic_timer_count();
        const uint64_t tsc_start  = rdtsc();

        uint64_t ns;
        do {
            ns = hpet_elapsed_ns(hpet_start);
        } while (ns < CALIBRATION_NS);
        const uint64_t apic_count = lapic_timer_count() - apic_start;
        const uint64_t tsc_count  = rdtsc() - tsc_start;

        /* Divided by the time that did pass, not the time asked for. */
        apic[i] = apic_count * 1000000000ULL / ns;
        tsc[i]  = tsc_count * 1000000000ULL / ns;
    }

    apic_hz = median(apic, CALIBRATION_RUNS);
    tsc_hz  = median(tsc, CALIBRATION_RUNS);
    if (apic_hz < TIMER_HZ || tsc_hz < 1000000) {
        timer_fatal("calibration found a clock that is not running", apic_hz);
    }

    serial_printf("[time]  Local APIC timer %u Hz, TSC %u Hz\n", apic_hz, tsc_hz);
    serial_printf("[time]  median of %u runs against the HPET, spread %u and %u ppm\n",
                  (uint64_t)CALIBRATION_RUNS, spread_ppm(apic, CALIBRATION_RUNS),
                  spread_ppm(tsc, CALIBRATION_RUNS));
}

/* -- the tick --------------------------------------------------------------- */

static void tick_handler(interrupt_frame_t *frame)
{
    (void)frame;
    const uint64_t now       = rdtsc();
    const uint64_t since_due = lapic_timer_count();

    /* Acknowledged straight away. Interrupts stay closed until iretq, so this
     * cannot nest; it only lets the APIC hold the next tick as pending. */
    lapic_eoi();
    ticks++;

    if (last_tsc != 0) {
        const uint64_t interval = now - last_tsc;
        const uint64_t jitter   = (interval > period_cycles) ? interval - period_cycles
                                                             : period_cycles - interval;
        hist_record(&interval_hist, interval);
        hist_record(&jitter_hist, jitter);
        if (jitter > late_cycles) {
            late_count++;
        }
        if (jitter > worst_jitter) {
            worst_jitter = jitter;
            worst_tick   = ticks;
        }
    }
    last_tsc = now;

    /* The APIC remembers one pending interrupt per vector, not how many. Two
     * ticks that fall due while interrupts are closed arrive as one, and that
     * has to be noticed. The interval does not show it reliably: a handler
     * that is always 0.4 periods late sees ordinary-looking intervals and
     * still loses ticks. The time the tick was *due* does, because due times
     * are whole periods apart however late the handler runs. The division is
     * on the failure path only. */
    const uint64_t due = now - ((since_due * tsc_per_apic) >> RATIO_SHIFT);
    if (last_due != 0 && due - last_due > period_cycles + period_cycles / 2) {
        lost_count += (due - last_due + period_cycles / 2) / period_cycles - 1;
    }
    last_due = due;

    sched_tick();

    hist_record(&handler_hist, rdtsc() - now);
}

void timer_init(void)
{
    calibrate();

    period_cycles = tsc_hz / TIMER_HZ;
    late_cycles   = period_cycles / (TIMER_PERIOD_NS / TIMER_LATE_NS);
    tsc_per_apic  = (tsc_hz << RATIO_SHIFT) / apic_hz;

    /* Rounded to nearest: truncating would make every tick early by up to one
     * count, always in the same direction. */
    const uint64_t count = (apic_hz + TIMER_HZ / 2) / TIMER_HZ;
    if (count > UINT32_MAX) {
        timer_fatal("the tick period does not fit the APIC timer", count);
    }

    idt_register_handler(LAPIC_VECTOR_TIMER, tick_handler);
    lapic_timer_start(LAPIC_VECTOR_TIMER, (uint32_t)count);
    __asm__ __volatile__("sti");

    serial_printf("[time]  tick on vector %x every %u timer counts, %u Hz\n",
                  (uint64_t)LAPIC_VECTOR_TIMER, count, (uint64_t)TIMER_HZ);
}

uint64_t timer_ticks(void)
{
    return ticks;
}

uint64_t timer_tick_tsc(void)
{
    return last_tsc;
}

uint64_t timer_cycles_to_ns(uint64_t cycles)
{
    /* Whole seconds apart from the rest, because cycles * 10^9 overflows 64
     * bits after a few seconds' worth. */
    return cycles / tsc_hz * 1000000000ULL +
           cycles % tsc_hz * 1000000000ULL / tsc_hz;
}

/* -- reports ---------------------------------------------------------------- */

void timer_stats_reset(void)
{
    /* The handler writes these, so it must not run in the middle. */
    const uint64_t flags = irq_save();
    hist_reset(&interval_hist);
    hist_reset(&jitter_hist);
    hist_reset(&handler_hist);
    last_tsc     = 0; /* clearing the histograms may delay a tick: not counted */
    late_count   = 0;
    lost_count   = 0;
    worst_jitter = 0;
    worst_tick   = 0;
    irq_restore(flags);
}

static void report_line(const char *label, const char *what, const histogram_t *h)
{
    serial_printf("[perf]  %s: %s min=%u median=%u p99=%u max=%u ns\n", label, what,
                  timer_cycles_to_ns(h->min),
                  timer_cycles_to_ns(hist_percentile(h, 50)),
                  timer_cycles_to_ns(hist_percentile(h, 99)),
                  timer_cycles_to_ns(h->max));
}

void timer_stats_report(const char *label)
{
    /* Copied first and printed after, because the serial port takes
     * milliseconds per line and the numbers would move meanwhile. Not under
     * cli: copying 24 KiB with interrupts closed would delay a tick, and the
     * report would be measuring itself. Instead, if a tick landed during the
     * copy it is simply done again. */
    static histogram_t interval, jitter, handler;
    uint64_t           seen, late, lost, worst, when;

    do {
        seen     = ticks;
        interval = interval_hist;
        jitter   = jitter_hist;
        handler  = handler_hist;
        late     = late_count;
        lost     = lost_count;
        worst    = worst_jitter;
        when     = worst_tick;
        __asm__ __volatile__("" : : : "memory");
    } while (ticks != seen);

    report_line(label, "interval", &interval);
    report_line(label, "jitter  ", &jitter);
    report_line(label, "handler ", &handler);
    serial_printf("[perf]  %s: %u of %u ticks off by more than %u us, %u lost, worst %u ns at tick %u\n",
                  label, late, interval.count, (uint64_t)TIMER_LATE_NS / 1000, lost,
                  timer_cycles_to_ns(worst), when);
}

/* -- self-test -------------------------------------------------------------- */

#define SELF_TEST_TICKS TIMER_HZ /* one second */

/* Waits for a tick count, but not forever: a timer that never fires has to
 * fail the boot, not hang it. Spins instead of halting, so that the baseline
 * does not include the time a sleeping CPU takes to wake up. */
static void wait_until(uint64_t target)
{
    const uint64_t start = rdtsc();

    while (ticks < target) {
        if (rdtsc() - start > 5 * tsc_hz) {
            timer_fatal("self-test: ticks stopped arriving", ticks);
        }
        __asm__ __volatile__("pause");
    }
}

void timer_self_test(void)
{
    /* Start on a tick, so that the measured stretch is whole periods. */
    wait_until(ticks + 1);
    const uint32_t hpet_start = hpet_read();
    const uint64_t first      = ticks;
    timer_stats_reset();

    wait_until(first + SELF_TEST_TICKS);
    const uint64_t ns = hpet_elapsed_ns(hpet_start);

    /* Two independent clocks have to agree: the ticks counted, and the HPET.
     * Lost ticks are added back, because they say something about the machine
     * and not about the calibration. Real hardware should lose none. QEMU
     * loses many: it is an ordinary program, and when the host wakes it late
     * two ticks become one. Without this the test would fail at random there;
     * with it, a wrong rate still fails everywhere. */
    const uint64_t expected = (SELF_TEST_TICKS + lost_count) * TIMER_PERIOD_NS;
    const uint64_t error    = (ns > expected) ? ns - expected : expected - ns;
    serial_printf("[time]  self-test: %u ticks + %u lost took %u us by the HPET\n",
                  (uint64_t)SELF_TEST_TICKS, lost_count, ns / 1000);
    if (error > expected / 100) {
        timer_fatal("self-test: tick rate is off by more than 1%, in us", error / 1000);
    }
    timer_stats_report("idle");
}
