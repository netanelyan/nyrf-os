/* Calibration and the tick. See include/kernel/clock.h for the plan. */

#include <kernel/clock.h>
#include <kernel/apic.h>
#include <kernel/cpu.h>
#include <kernel/hpet.h>
#include <kernel/idt.h>
#include <kernel/pit.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/stats.h>

#define NS_PER_SEC 1000000000ULL
#define FS_PER_MS  1000000000000ULL

static clock_info_t info;
static int          use_hpet;

/* ns = (cycles * ns_mult) >> 32. A division by the TSC frequency, done once
 * here instead of on every conversion. */
static uint64_t ns_mult;

static uint64_t tsc_at_init;
static uint64_t tsc_at_rtc;

/* Written only by the tick handler. Read elsewhere either as a single 64-bit
 * load, which is atomic on x86_64, or as a pair under irq_save(). volatile so
 * a polling loop re-reads them. */
static volatile uint64_t ticks;
static volatile uint64_t last_tick_tsc;

/* ticks is a timeline: it follows the TSC across a gap in the interrupts
 * (see clock_tick()). delivered counts the interrupts themselves. */
static volatile uint64_t delivered;
static uint64_t          start_tsc;
static uint64_t          caught_up;

static uint64_t        missed_ticks;
static uint64_t        window_max;
static uint64_t        anomaly_threshold;
static uint64_t        anomaly_total;
static clock_anomaly_t anomaly_log[CLOCK_ANOMALY_LOG];

/* -- calibration ---------------------------------------------------------- */

/* One measurement window. Returns its true length in nanoseconds, as the
 * reference measured it, and how far the TSC and the LAPIC timer moved in
 * that time.
 *
 * The three clocks cannot be read at the same instant, so the reads are
 * ordered the same way at both ends - reference, TSC, LAPIC - and the small
 * offsets between them cancel. */
static uint64_t measure_window(uint64_t *tsc_delta, uint32_t *lapic_delta)
{
    /* The LAPIC counts down, from as high as it can go so it cannot reach
     * zero inside the window at any plausible frequency. */
    lapic_timer_oneshot(0xFFFFFFFFu);

    if (use_hpet) {
        const uint64_t target = (CLOCK_CALIBRATION_MS * FS_PER_MS) / hpet_period_fs();

        const uint64_t h0 = hpet_read();
        const uint64_t t0 = rdtsc();
        const uint32_t a0 = lapic_timer_current();

        uint64_t h1;
        do {
            h1 = hpet_read();
        } while (hpet_elapsed(h0, h1) < target);

        const uint64_t t1 = rdtsc();
        const uint32_t a1 = lapic_timer_current();

        *tsc_delta   = t1 - t0;
        *lapic_delta = a0 - a1;
        /* ticks * fs-per-tick / 10^6 = ns. The product stays below 2^64 for
         * windows up to tens of seconds. */
        return hpet_elapsed(h0, h1) * hpet_period_fs() / 1000000ULL;
    }

    /* The PIT path. Its countdown starts on the PIT's next input clock edge
     * after the write, up to 838 ns later - an error of under 0.01% in a
     * 10 ms window, which is why this is acceptable as a fallback and why the
     * HPET is preferred. */
    const uint16_t count = (uint16_t)(PIT_HZ * CLOCK_CALIBRATION_MS / 1000);

    pit_oneshot_start(count);
    const uint64_t t0 = rdtsc();
    const uint32_t a0 = lapic_timer_current();

    while (!pit_oneshot_done()) {
        cpu_pause();
    }

    const uint64_t t1 = rdtsc();
    const uint32_t a1 = lapic_timer_current();

    *tsc_delta   = t1 - t0;
    *lapic_delta = a0 - a1;
    return (uint64_t)count * NS_PER_SEC / PIT_HZ;
}

/* Five elements; insertion sort is the honest choice. */
static void sort5(uint64_t *v)
{
    for (int i = 1; i < CLOCK_CALIBRATION_SAMPLES; i++) {
        uint64_t x = v[i];
        int      j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
}

static uint64_t spread_ppm(uint64_t min, uint64_t max, uint64_t median)
{
    return median ? (max - min) * 1000000ULL / median : 0;
}

void clock_init(void)
{
    use_hpet = hpet_init();
    if (use_hpet) {
        info.source    = "HPET";
        info.source_hz = 1000000000000000ULL / hpet_period_fs();
    } else {
        info.source    = "PIT";
        info.source_hz = PIT_HZ;
        serial_puts("[clock] falling back to the PIT for calibration\n");
    }

    uint64_t tsc_hz[CLOCK_CALIBRATION_SAMPLES];
    uint64_t lapic_hz[CLOCK_CALIBRATION_SAMPLES];

    for (int i = 0; i < CLOCK_CALIBRATION_SAMPLES; i++) {
        uint64_t tsc_delta;
        uint32_t lapic_delta;
        const uint64_t ns = measure_window(&tsc_delta, &lapic_delta);

        /* Both products fit easily: a 10 ms window at 5 GHz is 5*10^7 cycles,
         * times 10^9 is 5*10^16, under 2^64 = 1.8*10^19. */
        tsc_hz[i]   = tsc_delta * NS_PER_SEC / ns;
        lapic_hz[i] = (uint64_t)lapic_delta * NS_PER_SEC / ns;
    }
    lapic_timer_stop();

    sort5(tsc_hz);
    sort5(lapic_hz);

    info.tsc_hz       = tsc_hz[CLOCK_CALIBRATION_SAMPLES / 2];
    info.tsc_min_hz   = tsc_hz[0];
    info.tsc_max_hz   = tsc_hz[CLOCK_CALIBRATION_SAMPLES - 1];
    info.lapic_hz     = lapic_hz[CLOCK_CALIBRATION_SAMPLES / 2];
    info.lapic_min_hz = lapic_hz[0];
    info.lapic_max_hz = lapic_hz[CLOCK_CALIBRATION_SAMPLES - 1];

    /* Rounded to the nearest count. The tick period is then count/lapic_hz,
     * not exactly 1/CLOCK_HZ, and tick_cycles is derived from the count that
     * was actually programmed - so the rounding never shows up as jitter. */
    info.lapic_count = (uint32_t)((info.lapic_hz + CLOCK_HZ / 2) / CLOCK_HZ);
    info.tick_cycles = info.tsc_hz * info.lapic_count / info.lapic_hz;

    /* 10^9 << 32 is 4.3*10^18, inside 64 bits; so is the quotient. */
    ns_mult           = (NS_PER_SEC << 32) / info.tsc_hz;
    anomaly_threshold = info.tick_cycles / 10;
    tsc_at_init       = rdtsc();

    rtc_read(&info.boot_rtc);
    tsc_at_rtc = rdtsc();

    serial_printf("[clock] reference %s, %u kHz; %u windows of %u ms\n",
                  info.source, info.source_hz / 1000,
                  (uint64_t)CLOCK_CALIBRATION_SAMPLES, (uint64_t)CLOCK_CALIBRATION_MS);
    serial_printf("[clock] TSC   %u kHz (min %u, max %u, spread %u ppm)\n",
                  info.tsc_hz / 1000, info.tsc_min_hz / 1000, info.tsc_max_hz / 1000,
                  spread_ppm(info.tsc_min_hz, info.tsc_max_hz, info.tsc_hz));
    serial_printf("[clock] LAPIC %u kHz after /%u (min %u, max %u, spread %u ppm)\n",
                  info.lapic_hz / 1000, (uint64_t)LAPIC_TIMER_DIVIDE,
                  info.lapic_min_hz / 1000, info.lapic_max_hz / 1000,
                  spread_ppm(info.lapic_min_hz, info.lapic_max_hz, info.lapic_hz));
    serial_printf("[clock] tick %u Hz = LAPIC count %u = %u TSC cycles\n",
                  (uint64_t)CLOCK_HZ, (uint64_t)info.lapic_count, info.tick_cycles);
    serial_printf("[clock] RTC %u-%u-%u %u:%u:%u UTC\n",
                  (uint64_t)info.boot_rtc.year, (uint64_t)info.boot_rtc.month,
                  (uint64_t)info.boot_rtc.day, (uint64_t)info.boot_rtc.hour,
                  (uint64_t)info.boot_rtc.minute, (uint64_t)info.boot_rtc.second);
}

/* -- the tick ------------------------------------------------------------- */

/* Kept as short as it can be, because its own duration is part of every
 * task's latency. The order matters:
 *
 *   1. timestamp first, before anything else adds to the measurement
 *   2. jitter bookkeeping: two subtractions and a bucket increment
 *   3. EOI, so the APIC can latch the next tick while this one finishes
 *   4. the scheduler's share: accounting, sleepers, time slices
 *
 * The switch itself, if the scheduler wants one, happens after this returns,
 * in irq_dispatch(). */
static void clock_tick(interrupt_frame_t *frame)
{
    (void)frame;

    const uint64_t now  = rdtsc();
    const uint64_t prev = last_tick_tsc;
    last_tick_tsc       = now;
    delivered++;
    uint64_t n = ticks + 1;

    /* Catching up. A hypervisor busy elsewhere can merge several timer
     * interrupts into one - under WHPX a quarter of them, at times - and a
     * timeline that only counted interrupts would fall behind: sleeps would
     * run long and uptime slow. So after a long interval, the count is set
     * to the ticks the TSC says are due. Resynchronising, rather than
     * adding an estimate per gap, cannot run ahead under jitter: a late
     * tick followed by an early one leaves the count where the TSC puts it.
     * The division is only on this rare path.
     *
     * The timeline starts at the first tick taken, not at clock_start():
     * interrupts are still off there, for an unknown time, and that gap is
     * not one to catch up on - doing so later, all at once, would wake a
     * sleeper early. */
    if (delivered == 1) {
        start_tsc = now - info.tick_cycles;
    } else if (now - prev > info.tick_cycles + info.tick_cycles / 2) {
        const uint64_t due = (now - start_tsc + info.tick_cycles / 2) / info.tick_cycles;
        if (due > n) {
            caught_up += due - n;
            n = due;
        }
    }
    ticks = n;

    /* The first tick has no predecessor to measure from: clock_start() ran
     * with interrupts still off, an arbitrary time before it. */
    if (delivered > 1) {
        const uint64_t nominal  = info.tick_cycles;
        const uint64_t interval = now - prev;
        const uint64_t error    = interval > nominal ? interval - nominal : nominal - interval;

        hist_record(&stat_tick_error, error);
        if (error > window_max) {
            window_max = error;
        }

        if (error > anomaly_threshold) {
            anomaly_log[anomaly_total % CLOCK_ANOMALY_LOG] =
                (clock_anomaly_t){ .tick = n, .tsc = now, .interval = interval };
            anomaly_total++;

            /* A division, but only on this rare path. An interval of about
             * k periods means k - 1 ticks were never delivered. */
            if (interval > nominal + nominal / 2) {
                missed_ticks += (interval + nominal / 2) / nominal - 1;
            }
        }
    }

    lapic_eoi();
    sched_tick(n);
}

void clock_start(void)
{
    idt_register(IDT_VECTOR_TIMER, clock_tick);

    ticks         = 0;
    delivered     = 0;
    caught_up     = 0;
    last_tick_tsc = rdtsc();
    start_tsc     = last_tick_tsc;
    lapic_timer_periodic(IDT_VECTOR_TIMER, info.lapic_count);

    serial_printf("[clock] LAPIC timer periodic on vector %x, every %u counts\n",
                  (uint64_t)IDT_VECTOR_TIMER, (uint64_t)info.lapic_count);
}

/* -- reading the time ----------------------------------------------------- */

const clock_info_t *clock_info(void)
{
    return &info;
}

uint64_t clock_ticks(void)
{
    return ticks;
}

uint64_t clock_delivered_ticks(void)
{
    return delivered;
}

uint64_t clock_caught_up_ticks(void)
{
    return caught_up;
}

uint64_t clock_cycles_to_ns(uint64_t cycles)
{
    /* The 64x64 multiply has a 128-bit result; x86_64's mul produces exactly
     * that in RDX:RAX, so this is one instruction plus a shift - no library
     * call, which is the point of writing it with __int128. */
    return (uint64_t)(((unsigned __int128)cycles * ns_mult) >> 32);
}

uint64_t clock_tsc_to_ns(uint64_t tsc)
{
    return clock_cycles_to_ns(tsc - tsc_at_init);
}

uint64_t clock_now_ns(void)
{
    return clock_tsc_to_ns(rdtsc());
}

uint64_t clock_ms_to_ticks(uint64_t ms)
{
    return (ms * CLOCK_HZ + 999) / 1000;
}

void clock_tick_snapshot(uint64_t *t, uint64_t *tick_tsc)
{
    const uint64_t flags = irq_save();
    *t        = ticks;
    *tick_tsc = last_tick_tsc;
    irq_restore(flags);
}

void clock_walltime(rtc_time_t *out)
{
    *out = info.boot_rtc;
    rtc_add_seconds(out, clock_cycles_to_ns(rdtsc() - tsc_at_rtc) / NS_PER_SEC);
}

uint64_t clock_reference_now(void)
{
    return use_hpet ? hpet_read() : 0;
}

uint64_t clock_reference_ns(uint64_t start, uint64_t end)
{
    /* At 100 MHz and 10^7 fs per count, the product stays inside 64 bits
     * for windows of up to about five hours. */
    return use_hpet ? hpet_elapsed(start, end) * hpet_period_fs() / 1000000ULL : 0;
}

void clock_note_tick_isr(uint64_t cycles)
{
    hist_record(&stat_tick_isr, cycles);
}

uint64_t clock_missed_ticks(void)
{
    return missed_ticks;
}

uint64_t clock_anomaly_threshold(void)
{
    return anomaly_threshold;
}

unsigned clock_anomalies(clock_anomaly_t *out, unsigned max, uint64_t *total)
{
    const uint64_t flags = irq_save();

    const uint64_t n     = anomaly_total;
    const uint64_t kept  = n < CLOCK_ANOMALY_LOG ? n : CLOCK_ANOMALY_LOG;
    const uint64_t count = kept < max ? kept : max;

    /* The newest `count` entries, oldest first. */
    for (uint64_t i = 0; i < count; i++) {
        out[i] = anomaly_log[(n - count + i) % CLOCK_ANOMALY_LOG];
    }
    *total = n;

    irq_restore(flags);
    return (unsigned)count;
}

uint64_t clock_take_window_max(void)
{
    const uint64_t flags = irq_save();
    const uint64_t v     = window_max;
    window_max           = 0;
    irq_restore(flags);
    return v;
}

void clock_reset_counters(void)
{
    const uint64_t flags = irq_save();
    missed_ticks  = 0;
    anomaly_total = 0;
    irq_restore(flags);
}
