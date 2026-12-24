/* Calibration, the periodic tick, and its statistics. See
 * include/kernel/timer.h for which clock does what. */

#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/histogram.h>
#include <kernel/hpet.h>
#include <kernel/idt.h>
#include <kernel/lapic.h>
#include <kernel/pit.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/rtc.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

/* Long enough that the microsecond or so it takes to read the HPET is lost in
 * it, short enough that five of them do not show in the boot time. */
#define CALIBRATION_NS   (TIMER_CALIBRATION_MS * 1000000ULL)
#define CALIBRATION_RUNS TIMER_CALIBRATION_RUNS

#define RATIO_SHIFT 20

static uint64_t tsc_hz;
static uint64_t apic_hz;

/* ticks is a timeline, not a count of interrupts: when ticks are lost - two
 * merged into one while interrupts were closed, or a virtual machine not
 * scheduled in time - the handler finds out exactly how many (see below) and
 * moves the timeline on by that many too. Sleeps and uptime then follow real
 * time even on a host that drops a tenth of the interrupts, as WHPX can.
 * delivered counts the interrupts themselves, and caught_up the difference. */
static volatile uint64_t ticks;
static volatile uint64_t delivered;
static uint64_t          caught_up;

/* What `clock`, the status bar and bench read: the calibration, a fast
 * cycles-to-nanoseconds multiplier, and the wall clock. */
static timer_info_t info;
static uint64_t     ns_mult;     /* ns per cycle, 32.32 fixed point */
static uint64_t     tsc_at_init;
static uint64_t     tsc_at_rtc;
static uint64_t     window_max;  /* worst jitter since timer_take_window_max() */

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
/* One window against the PIT, for a machine without an HPET: channel 2 counts
 * down 10 ms at its fixed 1.193182 MHz and reports when it reaches zero. Its
 * frequency is a constant of the PC, which is all a ruler needs; it is only
 * slower to read and coarser than the HPET. */
static uint64_t pit_window(uint64_t *apic_count, uint64_t *tsc_count)
{
    const uint16_t count = (uint16_t)(PIT_HZ * CALIBRATION_NS / 1000000000ULL);

    pit_oneshot_start(count);
    const uint32_t apic_start = lapic_timer_count();
    const uint64_t tsc_start  = rdtsc();
    while (!pit_oneshot_done()) {
        cpu_pause();
    }
    *apic_count = lapic_timer_count() - apic_start;
    *tsc_count  = rdtsc() - tsc_start;
    return (uint64_t)count * 1000000000ULL / PIT_HZ;
}

static void calibrate(void)
{
    uint64_t apic[CALIBRATION_RUNS];
    uint64_t tsc[CALIBRATION_RUNS];
    const int use_hpet = hpet_present();

    for (int i = 0; i < CALIBRATION_RUNS; i++) {
        lapic_timer_count_start();

        uint64_t ns, apic_count, tsc_count;
        if (use_hpet) {
            /* Read in the same order at both ends, so that the time between
             * the reads is the same on each side and cancels out. */
            const uint32_t hpet_start = hpet_read();
            const uint32_t apic_start = lapic_timer_count();
            const uint64_t tsc_start  = rdtsc();

            do {
                ns = hpet_elapsed_ns(hpet_start);
            } while (ns < CALIBRATION_NS);
            apic_count = lapic_timer_count() - apic_start;
            tsc_count  = rdtsc() - tsc_start;
        } else {
            ns = pit_window(&apic_count, &tsc_count);
        }

        /* Divided by the time that did pass, not the time asked for. */
        apic[i] = apic_count * 1000000000ULL / ns;
        tsc[i]  = tsc_count * 1000000000ULL / ns;
    }

    apic_hz = median(apic, CALIBRATION_RUNS);
    tsc_hz  = median(tsc, CALIBRATION_RUNS);
    if (apic_hz < TIMER_HZ || tsc_hz < 1000000) {
        timer_fatal("calibration found a clock that is not running", apic_hz);
    }

    /* median() sorted them: the ends are the extremes. */
    info.source       = use_hpet ? "HPET" : "PIT";
    info.source_hz    = use_hpet ? 1000000000000000ULL / hpet_period_fs() : PIT_HZ;
    info.tsc_hz       = tsc_hz;
    info.tsc_min_hz   = tsc[0];
    info.tsc_max_hz   = tsc[CALIBRATION_RUNS - 1];
    info.lapic_hz     = apic_hz;
    info.lapic_min_hz = apic[0];
    info.lapic_max_hz = apic[CALIBRATION_RUNS - 1];

    serial_printf("[time]  Local APIC timer %u Hz, TSC %u Hz\n", apic_hz, tsc_hz);
    serial_printf("[time]  median of %u runs against the %s, spread %u and %u ppm\n",
                  (uint64_t)CALIBRATION_RUNS, info.source, spread_ppm(apic, CALIBRATION_RUNS),
                  spread_ppm(tsc, CALIBRATION_RUNS));
}

/* -- the tick --------------------------------------------------------------- */

/* TSC-deadline mode (timer.h): when the next tick is due, by the TSC. */
static int      deadline_mode;
static uint64_t next_due;

static void tick_handler(interrupt_frame_t *frame)
{
    (void)frame;
    const uint64_t now       = rdtsc();
    const uint64_t since_due = deadline_mode ? 0 : lapic_timer_count();

    /* Acknowledged straight away. Interrupts stay closed until iretq, so this
     * cannot nest; it only lets the APIC hold the next tick as pending. */
    lapic_eoi();
    delivered++;

    /* The APIC remembers one pending interrupt per vector, not how many. Two
     * ticks that fall due while interrupts are closed arrive as one, and that
     * has to be noticed. The interval does not show it reliably: a handler
     * that is always 0.4 periods late sees ordinary-looking intervals and
     * still loses ticks. The time the tick was *due* does, because due times
     * are whole periods apart however late the handler runs. The division is
     * on the failure path only.
     *
     * Because the count is exact, the timeline can take it: it moves on by
     * the lost ticks as well as this one, and stays with real time. */
    const uint64_t due  = deadline_mode ? next_due : now - ((since_due * tsc_per_apic) >> RATIO_SHIFT);
    uint64_t       lost = 0;
    if (deadline_mode) {
        /* The deadline is exact; ticks are lost only if this one ran a whole
         * period late - their deadlines passed without an interrupt each. */
        if (now - due >= period_cycles) {
            lost = (now - due) / period_cycles;
            lost_count += lost;
            caught_up += lost;
        }
        next_due = due + (1 + lost) * period_cycles;
        wrmsr(0x6E0, next_due);
    } else if (last_due != 0 && due - last_due > period_cycles + period_cycles / 2) {
        lost = (due - last_due + period_cycles / 2) / period_cycles - 1;
        lost_count += lost;
        caught_up += lost;
    }
    last_due = due;
    ticks += 1 + lost;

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
        if (jitter > window_max) {
            window_max = jitter;
        }
    }
    last_tsc = now;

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

    /* A 32.32 multiplier, so that converting cycles to nanoseconds is one
     * multiply and a shift instead of a division - cheap enough for the
     * status bar and the shell to do it all the time. */
    ns_mult          = (1000000000ULL << 32) / tsc_hz;
    info.lapic_count = (uint32_t)count;
    info.tick_cycles = period_cycles;

    /* The wall clock: the RTC once, the TSC from then on. */
    rtc_read(&info.boot_rtc);
    tsc_at_rtc  = rdtsc();
    tsc_at_init = tsc_at_rtc;
    serial_printf("[time]  RTC %u-%u-%u %u:%u:%u UTC\n", (uint64_t)info.boot_rtc.year,
                  (uint64_t)info.boot_rtc.month, (uint64_t)info.boot_rtc.day, (uint64_t)info.boot_rtc.hour,
                  (uint64_t)info.boot_rtc.minute, (uint64_t)info.boot_rtc.second);

    idt_register_handler(LAPIC_VECTOR_TIMER, tick_handler);
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (c & (1u << 24)) {
        /* TSC-deadline: every tick due a whole number of TSC periods from the
         * first, exactly, rather than whenever the APIC's own count says. */
        deadline_mode     = 1;
        info.tsc_deadline = 1;
        lapic_timer_deadline(LAPIC_VECTOR_TIMER);
        next_due = rdtsc() + period_cycles;
        wrmsr(0x6E0, next_due);
        __asm__ __volatile__("sti");
        serial_printf("[time]  tick on vector %x by TSC deadline, every %u cycles, %u Hz\n",
                      (uint64_t)LAPIC_VECTOR_TIMER, period_cycles, (uint64_t)TIMER_HZ);
    } else {
        lapic_timer_start(LAPIC_VECTOR_TIMER, (uint32_t)count);
        __asm__ __volatile__("sti");
        serial_printf("[time]  tick on vector %x every %u timer counts, %u Hz\n",
                      (uint64_t)LAPIC_VECTOR_TIMER, count, (uint64_t)TIMER_HZ);
    }
}

uint64_t timer_ticks(void)
{
    return ticks;
}

uint64_t timer_tick_tsc(void)
{
    return last_tsc;
}

void timer_tick_snapshot(uint64_t *t, uint64_t *tick_tsc)
{
    const uint64_t flags = irq_save();
    *t        = ticks;
    *tick_tsc = last_tsc;
    irq_restore(flags);
}

uint64_t timer_cycles_to_ns(uint64_t cycles)
{
    /* The 64x64 multiply has a 128-bit result, which x86_64's mul gives in
     * RDX:RAX: one instruction and a shift, no library call. */
    return (uint64_t)(((unsigned __int128)cycles * ns_mult) >> 32);
}

uint64_t timer_now_ns(void)
{
    return timer_cycles_to_ns(rdtsc() - tsc_at_init);
}

uint64_t timer_ms_to_ticks(uint64_t ms)
{
    return (ms * TIMER_HZ + 999) / 1000;
}

const timer_info_t *timer_info(void)
{
    return &info;
}

/* Seconds to add to the RTC's reading: set when the time comes from the
 * network (timer_set_unix_time). */
static int64_t wall_offset;

void timer_walltime(rtc_time_t *out)
{
    *out = info.boot_rtc;
    rtc_add_seconds(out, (uint64_t)((int64_t)(timer_cycles_to_ns(rdtsc() - tsc_at_rtc) / 1000000000ULL) + wall_offset));
}

uint64_t timer_delivered_ticks(void)
{
    return delivered;
}

uint64_t timer_caught_up_ticks(void)
{
    return caught_up;
}

uint64_t timer_lost_ticks(void)
{
    return lost_count;
}

uint64_t timer_late_ticks(void)
{
    return late_count;
}

uint64_t timer_take_window_max(void)
{
    const uint64_t flags = irq_save();
    const uint64_t worst = window_max;
    window_max           = 0;
    irq_restore(flags);
    return worst;
}

const histogram_t *timer_jitter_histogram(void)
{
    return &jitter_hist;
}

const histogram_t *timer_handler_histogram(void)
{
    return &handler_hist;
}

uint64_t timer_reference_now(void)
{
    return hpet_present() ? hpet_read64() : 0;
}

uint64_t timer_reference_ns(uint64_t start, uint64_t end)
{
    if (!hpet_present()) {
        return 0;
    }
    /* counts * fs-per-count / 10^6 is nanoseconds. In two parts rather than
     * through a 128-bit product: dividing a 128-bit number is a call to
     * libgcc's __udivti3 with GCC, and a freestanding kernel links no libgcc.
     * Neither part can overflow - the remainder is below 10^6, and a period
     * at most 10^8 fs. */
    const uint64_t counts = end - start;
    const uint64_t fs     = hpet_period_fs();
    return counts / 1000000ULL * fs + counts % 1000000ULL * fs / 1000000ULL;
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
    const uint32_t hpet_start = hpet_present() ? hpet_read() : 0;
    const uint64_t tsc_start  = rdtsc();
    const uint64_t first      = ticks;
    timer_stats_reset();

    wait_until(first + SELF_TEST_TICKS);
    const uint64_t ns = hpet_present() ? hpet_elapsed_ns(hpet_start) : timer_cycles_to_ns(rdtsc() - tsc_start);

    /* Two independent clocks have to agree: the ticks counted, and the HPET.
     * Lost ticks are part of the count, because the timeline moves on by them
     * (see the handler): they say something about the machine, not about the
     * calibration. Real hardware should lose none. QEMU loses many: it is an
     * ordinary program, and when the host wakes it late two ticks become one.
     * Either way a wrong rate fails. Without an HPET the second clock is the
     * TSC, calibrated against the PIT - weaker, but still an independent
     * oscillator from the APIC timer's. */
    const uint64_t expected = SELF_TEST_TICKS * TIMER_PERIOD_NS;
    const uint64_t error    = (ns > expected) ? ns - expected : expected - ns;
    serial_printf("[time]  self-test: %u ticks (%u of them lost and caught up) took %u us by the %s\n",
                  (uint64_t)SELF_TEST_TICKS, lost_count, ns / 1000, hpet_present() ? "HPET" : "TSC");
    if (error > expected / 100) {
        timer_fatal("self-test: tick rate is off by more than 1%, in us", error / 1000);
    }
    timer_stats_report("idle");
}

/* Days since 1970-01-01 of a date: Howard Hinnant's days_from_civil, which
 * counts years from March so that the leap day is the last day of a year. */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int zone_minutes;

void timer_set_zone(int minutes)
{
    zone_minutes = minutes < -14 * 60 ? -14 * 60 : minutes > 14 * 60 ? 14 * 60 : minutes;
}

int timer_zone(void)
{
    return zone_minutes;
}

void timer_localtime(rtc_time_t *out)
{
    const int64_t t = (int64_t)timer_unix_time() + (int64_t)zone_minutes * 60;
    rtc_from_unix(t > 0 ? (uint64_t)t : 0, out);
}

int timer_zone_parse(const char *s, int *minutes)
{
    while (*s == ' ') {
        s++;
    }
    if ((s[0] | 32) == 'u' && (s[1] | 32) == 't' && (s[2] | 32) == 'c') {
        s += 3;
    } else if ((s[0] | 32) == 'g' && (s[1] | 32) == 'm' && (s[2] | 32) == 't') {
        s += 3;
    }
    if (*s == '\0' || *s == '\n') {
        *minutes = 0;
        return 1;
    }
    const int sign = *s == '-' ? -1 : *s == '+' ? 1 : 0;
    if (sign == 0) {
        return 0;
    }
    s++;
    int h = 0, m = 0, digits = 0;
    while (*s >= '0' && *s <= '9' && digits < 2) {
        h = h * 10 + (*s++ - '0');
        digits++;
    }
    if (digits == 0) {
        return 0;
    }
    if (*s == ':') {
        s++;
        if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') {
            return 0;
        }
        m = (s[0] - '0') * 10 + (s[1] - '0');
        s += 2;
    }
    if ((*s != '\0' && *s != '\n' && *s != ' ') || h > 14 || m > 59) {
        return 0;
    }
    *minutes = sign * (h * 60 + m);
    return 1;
}

void timer_zone_name(int minutes, char *out, unsigned cap)
{
    const int a = minutes < 0 ? -minutes : minutes;
    if (minutes == 0) {
        ksnprintf(out, cap, "UTC");
    } else if (a % 60 == 0) {
        ksnprintf(out, cap, "UTC%c%d", minutes < 0 ? '-' : '+', a / 60);
    } else {
        ksnprintf(out, cap, "UTC%c%d:%02d", minutes < 0 ? '-' : '+', a / 60, a % 60);
    }
}

#define ZONE_FILE NYSH_HOME "/.config/timezone"

void timer_zone_load(void)
{
    char    *data;
    uint64_t len;
    int      m;
    if (vfs_read_file(ZONE_FILE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    if (timer_zone_parse(data, &m)) {
        timer_set_zone(m);
    }
    kfree(data);
}

int timer_zone_save(void)
{
    char line[24];
    timer_zone_name(zone_minutes, line, sizeof(line) - 1);
    const size_t n = strlen(line);
    line[n]        = '\n';
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    return vfs_write_file(ZONE_FILE, NULL, line, n + 1, 0);
}

uint64_t timer_unix_time(void)
{
    if (tsc_hz == 0) {
        return 0; /* before timer_init(): no clock yet */
    }
    const rtc_time_t *t    = &info.boot_rtc;
    const int64_t     days = days_from_civil(t->year, t->month, t->day);
    const uint64_t    boot = (uint64_t)days * 86400 + t->hour * 3600u + t->minute * 60u + t->second;
    return (uint64_t)((int64_t)(boot + timer_cycles_to_ns(rdtsc() - tsc_at_rtc) / 1000000000ULL) + wall_offset);
}

int64_t timer_set_unix_time(uint64_t t)
{
    const int64_t change = (int64_t)t - (int64_t)timer_unix_time();
    wall_offset += change;
    return change;
}
