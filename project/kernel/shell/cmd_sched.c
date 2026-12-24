/* The scheduler and the clock under load: tasks, latency statistics, the
 * POC 2 benchmark, and a live monitor. */

#include <kernel/nysh.h>
#include <kernel/lapic.h>
#include <kernel/ioapic.h>
#include <kernel/serial.h>
#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/input.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/stats.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

static int parse_u64(const char *s, uint64_t *out)
{
    uint64_t v = 0;
    if (s == NULL || *s == '\0') {
        return 0;
    }
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9') {
            return 0;
        }
        v = v * 10 + (uint64_t)(*s - '0');
    }
    *out = v;
    return 1;
}

static const char *us(char *b, size_t cap, uint64_t cycles)
{
    return ui_duration(b, cap, timer_cycles_to_ns(cycles));
}

static const char *state_color(uint8_t s)
{
    switch (s) {
    case SCHED_STATE_RUNNING:  return C_BOLD C_GREEN;
    case SCHED_STATE_READY:    return C_CYAN;
    case SCHED_STATE_SLEEPING: return C_BLUE;
    case SCHED_STATE_BLOCKED:  return C_YELLOW;
    default:            return C_GREY;
    }
}

/* -- the tasks the shell can start ------------------------------------------ */

/* Pure CPU load: never sleeps, never yields, so it stops running only when
 * the timer takes the CPU away. If the shell stays responsive while these
 * run, preemption works. */
static void spin_main(void *arg)
{
    (void)arg;
    volatile uint64_t n = 0;
    for (;;) {
        n++;
    }
}

/* The periodic task: wakes every `period` ticks, as a frame loop would,
 * through the scheduler's periods (sched_set_period()), and measures each
 * wake-up - latency from the tick that should have woken it, and how far the
 * interval since the last one was from the period. An overrun is a period
 * missed, as sched_wait_period() reports it, or a wake-up on a later tick
 * than the one it was due on. */
static volatile int rt_stop_requested;
static volatile int rt_id = -1;
static uint64_t     rt_period_ticks;
static uint64_t     rt_overruns;

static void rt_main(void *arg)
{
    const uint64_t period        = (uint64_t)(uintptr_t)arg;
    const uint64_t tick_cycles   = timer_info()->tick_cycles;
    const uint64_t period_cycles = period * tick_cycles;

    /* The release ticks the scheduler uses, followed here so that latency
     * can be measured from the one each wake-up was due on. */
    const uint64_t flags = irq_save(); /* both from the same tick */
    sched_set_period(period);
    uint64_t next = timer_ticks() + period;
    irq_restore(flags);
    uint64_t prev_wake = 0;

    while (!rt_stop_requested) {
        const uint64_t missed = sched_wait_period();
        if (missed != 0) {
            rt_overruns += missed;
            next += missed * period; /* the schedule keeps its phase */
            prev_wake = 0;
        }

        /* The tick first, then the TSC: the TSC only moves forwards, so the
         * wake time can never be earlier than the tick it is measured from,
         * even if the CPU stalled between the two reads. */
        uint64_t tick, tick_tsc;
        timer_tick_snapshot(&tick, &tick_tsc);
        const uint64_t woke = rdtsc();

        if (tick != next) {
            rt_overruns++;
        }
        hist_record(&stat_rt_latency, woke - tick_tsc + (tick - next) * tick_cycles);

        if (prev_wake != 0) {
            const uint64_t interval = woke - prev_wake;
            hist_record(&stat_rt_period, interval > period_cycles ? interval - period_cycles
                                                                  : period_cycles - interval);
        }
        prev_wake = woke;
        next += period;
    }
    rt_id = -1;
}

static int rt_start(uint64_t period)
{
    if (rt_id >= 0 && sched_task_alive((uint32_t)rt_id)) {
        return -1;
    }
    rt_stop_requested = 0;
    rt_period_ticks   = period;
    rt_id             = sched_create("rt", rt_main, (void *)(uintptr_t)period, SCHED_PRIO_RT);
    return rt_id;
}

static void rt_stop(void)
{
    if (rt_id < 0) {
        return;
    }
    rt_stop_requested = 1;
    for (int i = 0; i < 100 && rt_id >= 0 && sched_task_alive((uint32_t)rt_id); i++) {
        sched_sleep(rt_period_ticks + 1);
    }
    rt_id = -1;
}

static int kill_spinners(void)
{
    task_info_t tasks[SCHED_SNAPSHOT_MAX];
    const int   n      = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);
    int         killed = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(tasks[i].name, "spin") == 0 && sched_kill(tasks[i].id) == 0) {
            killed++;
        }
    }
    return killed;
}

/* -- ps ---------------------------------------------------------------------- */

static int cmd_ps(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    task_info_t    tasks[SCHED_SNAPSHOT_MAX];
    const int      n   = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);
    const uint64_t now = timer_ticks();

    term_puts("\n  " C_BOLD C_GREY " ID  NAME        PRI  STATE      CPU                     TICKS   SWITCHES  STACK"
              C_RESET "\n");
    for (int i = 0; i < n; i++) {
        const task_info_t *t     = &tasks[i];
        const uint64_t     alive = now - t->spawn_tick;
        const unsigned     share = alive ? (unsigned)(t->ticks_run * 1000 / alive) : 0;

        char   bar[256];
        size_t bl = 0;
        bar[0]    = '\0';
        ui_bar(bar, sizeof(bar), &bl, share, 10, t->id == 0 ? C_GREY : C_GREEN);

        char stack[24];
        if (t->stack_used != 0) {
            ksnprintf(stack, sizeof(stack), "%u.%u KiB", t->stack_used / 1024, (t->stack_used % 1024) * 10 / 1024);
        } else {
            ksnprintf(stack, sizeof(stack), C_GREY "boot" C_RESET);
        }
        term_printf("  %3u  " C_BOLD "%-10s" C_RESET " %3u  %s%-9s" C_RESET "  %s %3u.%u%%  %9lu  %9lu  %s\n",
                    t->id, t->name, t->prio, state_color(t->state), sched_state_name(t->state), bar,
                    share / 10, share % 10, t->ticks_run, t->switches_in, stack);
    }
    term_puts("\n");
    return 0;
}

/* -- spin, rt, kill ------------------------------------------------------------ */

static int cmd_spin(int argc, char **argv)
{
    uint64_t count = 1, prio = SCHED_PRIO_BACKGROUND;
    if ((argc > 1 && !parse_u64(argv[1], &count)) ||
        (argc > 2 && (!parse_u64(argv[2], &prio) || prio < 1 || prio >= SCHED_PRIORITIES))) {
        term_puts(C_RED "usage: spin [n] [priority 1-31]" C_RESET "\n");
        return 1;
    }
    for (uint64_t i = 0; i < count; i++) {
        const int id = sched_create("spin", spin_main, NULL, (uint32_t)prio);
        if (id < 0) {
            term_puts(C_RED "spin: no free task slots" C_RESET "\n");
            return 1;
        }
        term_printf(C_GREEN G_CHECK C_RESET " spin task " C_BOLD "%d" C_RESET " at priority %lu\n", id, prio);
    }
    return 0;
}

static void complete_kill(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi != 1) {
        return;
    }
    completion_add(out, "spin", "every spin task");
    task_info_t tasks[SCHED_SNAPSHOT_MAX];
    const int   n = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);
    for (int i = 0; i < n; i++) {
        if (tasks[i].id != 0 && strcmp(tasks[i].name, "shell") != 0) {
            char id[12];
            ksnprintf(id, sizeof(id), "%u", tasks[i].id);
            completion_add(out, id, strcmp(tasks[i].name, "spin") == 0 ? "spin" : "rt");
        }
    }
}

static int cmd_kill(int argc, char **argv)
{
    uint64_t id;
    if (argc == 2 && strcmp(argv[1], "spin") == 0) {
        term_printf(C_GREEN G_CHECK C_RESET " killed %d spin task(s)\n", kill_spinners());
        return 0;
    }
    if (argc != 2 || !parse_u64(argv[1], &id)) {
        term_puts(C_RED "usage: kill <id> | kill spin" C_RESET "\n");
        return 1;
    }
    if (rt_id >= 0 && id == (uint64_t)rt_id) {
        rt_stop();
        term_puts(C_GREEN G_CHECK C_RESET " stopped rt\n");
        return 0;
    }
    if (sched_kill((uint32_t)id) != 0) {
        term_printf(C_RED "kill: cannot kill task %lu" C_RESET "\n", id);
        return 1;
    }
    term_printf(C_GREEN G_CHECK C_RESET " killed task %lu\n", id);
    return 0;
}

static void complete_rt(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        completion_add(out, "stop", "end the periodic task");
        completion_add(out, "1", "ms period");
        completion_add(out, "5", "ms period");
        completion_add(out, "16", "ms period, a 60 Hz frame");
    }
}

static int cmd_rt(int argc, char **argv)
{
    uint64_t ms = 10;
    if (argc > 1 && strcmp(argv[1], "stop") == 0) {
        rt_stop();
        term_puts(C_GREEN G_CHECK C_RESET " rt stopped\n");
        return 0;
    }
    if (argc > 1 && (!parse_u64(argv[1], &ms) || ms == 0)) {
        term_puts(C_RED "usage: rt [period in ms] | rt stop" C_RESET "\n");
        return 1;
    }
    const int id = rt_start(timer_ms_to_ticks(ms));
    if (id < 0) {
        term_puts(C_RED "rt: already running, or no free task slot" C_RESET "\n");
        return 1;
    }
    term_printf(C_GREEN G_CHECK C_RESET " rt task " C_BOLD "%d" C_RESET " wakes every %lu ms at priority %d "
                C_GREY "(see stats)" C_RESET "\n", id, ms, SCHED_PRIO_RT);
    return 0;
}

/* -- stats ---------------------------------------------------------------------- */

static histogram_t snap; /* 2 KiB: static rather than on the 16 KiB stack */

/* The distribution as a sparkline: the histogram's buckets from the minimum
 * to the maximum, merged into `width` columns. */
static void distribution(char *buf, size_t cap, size_t *len, const histogram_t *h, int width)
{
    uint64_t col[32] = { 0 };
    uint64_t peak    = 0;
    int      lo = -1, hi = -1;
    for (int i = 0; i < (int)HIST_BUCKETS; i++) {
        if (h->bucket[i]) {
            lo = lo < 0 ? i : lo;
            hi = i;
        }
    }
    if (lo < 0) {
        return;
    }
    const int span = hi - lo + 1;
    for (int i = lo; i <= hi; i++) {
        col[(i - lo) * width / span] += h->bucket[i];
    }
    for (int i = 0; i < width; i++) {
        peak = col[i] > peak ? col[i] : peak;
    }
    ui_sparkline(buf, cap, len, col, width, peak);
}

static void stat_row(const char *name, const histogram_t *live)
{
    hist_snapshot(&snap, live);
    if (snap.count == 0) {
        term_printf("  %-17s " C_GREY "%9s" C_RESET "\n", name, "-");
        return;
    }
    char a[24], b[24], c[24], d[24];
    char   spark[160];
    size_t sl = 0;
    spark[0]  = '\0';
    distribution(spark, sizeof(spark), &sl, &snap, 16);
    term_printf("  %-17s %9lu %10s %10s " C_YELLOW "%10s" C_RESET " " C_BOLD "%10s" C_RESET "   " C_CYAN "%s" C_RESET "\n",
                name, snap.count, us(a, sizeof(a), snap.min), us(b, sizeof(b), hist_percentile(&snap, 50)),
                us(c, sizeof(c), hist_percentile(&snap, 99)), us(d, sizeof(d), snap.max), spark);
}

static void print_stats(void)
{
    char a[24], b[24];

    term_puts("\n  " C_BOLD C_GREY "metric              samples        min        p50        p99        max   distribution"
              C_RESET "\n");
    stat_row("tick error", timer_jitter_histogram());
    stat_row("timer isr", timer_handler_histogram());
    stat_row("rt wake latency", &stat_rt_latency);
    stat_row("rt period error", &stat_rt_period);
    stat_row("input latency", &stat_input_latency);

    term_printf("\n  " C_GREY "ticks     lost " C_RESET "%lu" C_GREY " (caught up " C_RESET "%lu" C_GREY " since boot)  "
                G_MIDDOT "  late " C_RESET "%lu" C_GREY " (off by > %lu " G_MICRO "s)  " G_MIDDOT "  rt overruns "
                C_RESET "%lu\n", timer_lost_ticks(), timer_caught_up_ticks(), timer_late_ticks(),
                (uint64_t)TIMER_LATE_NS / 1000, rt_overruns);
    term_printf("  " C_GREY "kernel    switches " C_RESET "%lu" C_GREY "  " G_MIDDOT "  dropped input " C_RESET
                "%lu" C_GREY "  " G_MIDDOT "  spurious " C_RESET "%u" C_GREY "  " G_MIDDOT "  serial dropped "
                C_RESET "%lu\n",
                sched_switch_count(), input_dropped(), lapic_spurious_count(), serial_tx_dropped());
    term_printf("  " C_GREY "kernel's own bound on tick delay: interrupts off at most " C_RESET C_BOLD "%s" C_RESET
                C_GREY ", longest handler " C_RESET C_BOLD "%s" C_RESET "\n\n",
                us(a, sizeof(a), stats_irqoff_max()), us(b, sizeof(b), stats_irq_max()));
}

static void reset_measurements(void)
{
    stats_reset_all(); /* the tick's statistics too (stats.h) */
    rt_overruns = 0;
}

static void complete_stats(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        completion_add(out, "reset", "start the histograms over");
    }
}

static int cmd_stats(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "reset") == 0) {
        reset_measurements();
        term_puts(C_GREEN G_CHECK C_RESET " statistics reset\n");
        return 0;
    }
    print_stats();
    return 0;
}

/* -- bench ------------------------------------------------------------------------ */

#define BENCH_SPINNERS 3
#define BENCH_RT_MS    5

static int cmd_bench(int argc, char **argv)
{
    uint64_t seconds = 10;
    if (argc > 1 && (!parse_u64(argv[1], &seconds) || seconds == 0 || seconds > 3600)) {
        term_puts(C_RED "usage: bench [seconds]" C_RESET "\n");
        return 1;
    }

    rt_stop();
    kill_spinners();

    term_printf("\n  " C_BOLD "bench" C_RESET C_GREY " " G_MIDDOT " %d spinners at priority %d " G_MIDDOT
                " rt every %d ms at priority %d " G_MIDDOT " %lu s" C_RESET "\n",
                BENCH_SPINNERS, SCHED_PRIO_BACKGROUND, BENCH_RT_MS, SCHED_PRIO_RT, seconds);

    int spin_ids[BENCH_SPINNERS];
    for (int i = 0; i < BENCH_SPINNERS; i++) {
        spin_ids[i] = sched_create("spin", spin_main, NULL, SCHED_PRIO_BACKGROUND);
    }
    if (rt_start(timer_ms_to_ticks(BENCH_RT_MS)) < 0) {
        term_puts(C_RED "  bench: could not start rt" C_RESET "\n");
    }

    reset_measurements();
    const uint64_t ref0    = timer_reference_now();
    const uint64_t tsc0    = rdtsc();
    const uint64_t ticks0  = timer_ticks();
    const uint64_t delivered0 = timer_delivered_ticks();
    const uint64_t switch0 = sched_switch_count();

    /* A progress bar, redrawn once a second on one line. The seconds are
     * counted from the start, so the window is exactly what was asked. */
    for (uint64_t s = 0; s < seconds; s++) {
        char   bar[512];
        size_t bl = 0;
        bar[0]    = '\0';
        ui_bar(bar, sizeof(bar), &bl, (unsigned)(s * 1000 / seconds), 40, C_CYAN);
        term_printf("\r  %s " C_GREY "%lu/%lu s  Ctrl+C stops" C_RESET "\x1b[K", bar, s, seconds);
        if (nysh_sleep_until(ticks0 + (s + 1) * TIMER_HZ)) {
            rt_stop();
            kill_spinners();
            term_printf("\r\x1b[K  " C_YELLOW "bench stopped after %lu s" C_RESET "\n", s);
            return NYSH_INTERRUPTED;
        }
        nysh_status_update();
    }
    term_puts("\r\x1b[K");

    const uint64_t ref1    = timer_reference_now();
    const uint64_t tsc1    = rdtsc();
    const uint64_t ticks1  = timer_ticks();
    const uint64_t delivered1 = timer_delivered_ticks();
    const uint64_t switch1 = sched_switch_count();
    const uint64_t missed  = timer_lost_ticks();
    /* The kernel's own bounds, read at the end of the window: what
     * follows - copying the histograms to print them - closes interrupts
     * itself, and would otherwise report its own copying. */
    const uint64_t irqoff  = stats_irqoff_max();
    const uint64_t irqmax  = stats_irq_max();

    task_info_t tasks[SCHED_SNAPSHOT_MAX];
    const int   n = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);
    uint64_t    share[BENCH_SPINNERS];
    uint64_t    smin = ~0ULL, smax = 0;
    for (int i = 0; i < BENCH_SPINNERS; i++) {
        share[i] = 0;
        for (int k = 0; k < n; k++) {
            if (spin_ids[i] >= 0 && tasks[k].id == (uint32_t)spin_ids[i]) {
                share[i] = tasks[k].ticks_run * 1000 / (ticks1 - ticks0);
            }
        }
        smin = share[i] < smin ? share[i] : smin;
        smax = share[i] > smax ? share[i] : smax;
    }

    rt_stop();
    kill_spinners();

    /* The calibration, checked end to end against the reference over the
     * whole window. Ticks are counted as delivered, not estimated: the
     * missed-tick count is inferred from long intervals and over-counts
     * under jitter, so it is shown separately. Positive ppm means fast. */
    const timer_info_t *ci       = timer_info();
    const uint64_t      counted  = delivered1 - delivered0;
    const uint64_t      ref_ns   = timer_reference_ns(ref0, ref1);
    const uint64_t      tsc_ns   = timer_cycles_to_ns(tsc1 - tsc0);
    const uint64_t      tick_ps  = (uint64_t)ci->lapic_count * 1000000000000ULL / ci->lapic_hz;
    const uint64_t      expected = ref_ns ? (ref_ns * 1000 + tick_ps / 2) / tick_ps
                                          : (tsc1 - tsc0 + ci->tick_cycles / 2) / ci->tick_cycles;
    const int64_t       tsc_ppm  = ref_ns ? ((int64_t)tsc_ns - (int64_t)ref_ns) * 1000000 / (int64_t)ref_ns : 0;
    const int64_t       tick_ppm = expected ? ((int64_t)counted - (int64_t)expected) * 1000000 / (int64_t)expected : 0;

    if (ref_ns) {
        term_printf("  " C_GREY "reference  " C_RESET "%s %lu.%06lu s" C_GREY ", TSC " C_RESET "%lu.%06lu s"
                    C_GREY " (" C_RESET "%+ld ppm" C_GREY ")" C_RESET "\n",
                    ci->source, ref_ns / 1000000000, (ref_ns / 1000) % 1000000,
                    tsc_ns / 1000000000, (tsc_ns / 1000) % 1000000, tsc_ppm);
    }
    term_printf("  " C_GREY "ticks      " C_RESET "%lu delivered" C_GREY ", " C_RESET "%lu expected" C_GREY
                " from the %s (" C_RESET "%+ld ppm" C_GREY "), " C_RESET "%s%lu missed" C_RESET C_GREY
                " (estimated)" C_RESET "\n",
                counted, expected, ref_ns ? ci->source : "TSC", tick_ppm, missed ? C_YELLOW : C_GREEN, missed);

    term_puts("  " C_GREY "fairness   " C_RESET);
    for (int i = 0; i < BENCH_SPINNERS; i++) {
        char   bar[256];
        size_t bl = 0;
        bar[0]    = '\0';
        ui_bar(bar, sizeof(bar), &bl, (unsigned)share[i] * 3, 10, C_GREEN);
        term_printf("%s %lu.%lu%%   ", bar, share[i] / 10, share[i] % 10);
    }
    term_printf(C_GREY "spread %lu.%lu points" C_RESET "\n", (smax - smin) / 10, (smax - smin) % 10);
    term_printf("  " C_GREY "switches   " C_RESET "%lu" C_GREY " (%lu per second)" C_RESET "\n",
                switch1 - switch0, (switch1 - switch0) / seconds);
    print_stats();

    /* One line for machines: tools/check.py reads it. Values in ns. */
    static const char *const        key[]    = { "tick", "isr", "rt", "period" };
    const histogram_t *const        metric[] = { timer_jitter_histogram(), timer_handler_histogram(),
                                                 &stat_rt_latency, &stat_rt_period };
    char result[512];
    int  len = ksnprintf(result, sizeof(result),
                         "bench-result ticks=%lu expected=%lu missed=%lu tick_ppm=%ld "
                         "ref_ns=%lu tsc_ppm=%ld rt_overruns=%lu share_min=%lu share_max=%lu "
                         "switches=%lu irqoff_max_ns=%lu irq_max_ns=%lu",
                         counted, expected, missed, tick_ppm, ref_ns, tsc_ppm, rt_overruns,
                         smin, smax, switch1 - switch0,
                         timer_cycles_to_ns(irqoff), timer_cycles_to_ns(irqmax));
    for (int i = 0; i < 4; i++) {
        hist_snapshot(&snap, metric[i]);
        len += ksnprintf(result + len, sizeof(result) - (size_t)len,
                         " %s_samples=%lu %s_p99_ns=%lu %s_max_ns=%lu", key[i], snap.count,
                         key[i], timer_cycles_to_ns(hist_percentile(&snap, 99)), key[i],
                         timer_cycles_to_ns(snap.max));
    }
    term_printf(C_GREY "%s" C_RESET "\n\n", result);
    return 0;
}

/* -- sleep -------------------------------------------------------------------------- */

static int cmd_sleep(int argc, char **argv)
{
    uint64_t ms;
    if (argc != 2 || !parse_u64(argv[1], &ms)) {
        term_puts(C_RED "usage: sleep <ms>" C_RESET "\n");
        return 1;
    }
    const uint64_t t0 = timer_now_ns();
    if (nysh_sleep_ms(ms)) {
        char d[24];
        term_printf(C_GREY "^C" C_RESET C_YELLOW " woke after %s" C_RESET "\n",
                    ui_duration(d, sizeof(d), timer_now_ns() - t0));
        return NYSH_INTERRUPTED;
    }
    char d[24];
    term_printf(C_GREY "slept " C_RESET "%s" C_GREY " (asked for %lu ms)" C_RESET "\n",
                ui_duration(d, sizeof(d), timer_now_ns() - t0), ms);
    return 0;
}

/* -- top ------------------------------------------------------------------------------- */

#define TOP_HISTORY 160

static NYSH_STATE uint64_t top_load[TOP_HISTORY];
static NYSH_STATE uint64_t top_jitter[TOP_HISTORY];

static void push(uint64_t *ring, uint64_t v)
{
    for (int i = 0; i + 1 < TOP_HISTORY; i++) {
        ring[i] = ring[i + 1];
    }
    ring[TOP_HISTORY - 1] = v;
}

static int cmd_top(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    uint64_t interval_ms = 500;
    uint64_t prev_ticks[SCHED_SNAPSHOT_MAX] = { 0 };
    uint32_t prev_ids[SCHED_SNAPSHOT_MAX]   = { 0 };
    int      prev_n = 0;
    uint64_t last_t = timer_ticks(), last_idle = sched_idle_ticks(), last_sw = sched_switch_count();

    memset(top_load, 0, sizeof(top_load));
    memset(top_jitter, 0, sizeof(top_jitter));
    stats_reset_all();

    term_puts("\x1b[?1049h\x1b[?25l");
    for (;;) {
        const uint64_t now   = timer_ticks();
        const uint64_t idle  = sched_idle_ticks();
        const uint64_t sw    = sched_switch_count();
        const uint64_t dt    = now - last_t ? now - last_t : 1;
        const uint64_t load  = 1000 - ((idle - last_idle) * 1000 / dt > 1000 ? 1000 : (idle - last_idle) * 1000 / dt);
        const uint64_t swps  = (sw - last_sw) * TIMER_HZ / dt;

        hist_snapshot(&snap, timer_jitter_histogram());
        push(top_load, load);
        push(top_jitter, timer_cycles_to_ns(snap.max));
        stats_reset_all();

        task_info_t tasks[SCHED_SNAPSHOT_MAX];
        const int   n = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);

        const int cols  = term_cols();
        const int graph = cols - 30 < TOP_HISTORY / 2 ? cols - 30 : TOP_HISTORY / 2; /* cells */
        char      line[2048];
        size_t    l;

        term_puts("\x1b[H");
        rtc_time_t wall;
        timer_localtime(&wall);
        const uint64_t secs = now / TIMER_HZ;
        char head[256];
        ksnprintf(head, sizeof(head), " " C_BOLD C_CYAN G_DIAMOND " top" C_RESET C_GREY "  up %lu:%02lu:%02lu "
                  G_MIDDOT " %d Hz " G_MIDDOT " %d tasks " G_MIDDOT " %lu switches/s" C_RESET,
                  secs / 3600, (secs / 60) % 60, secs % 60, TIMER_HZ, n, swps);
        term_printf("%s\x1b[K\x1b[%dG" C_BOLD "%02u:%02u:%02u " C_RESET "\n\n", head, cols - 9,
                    wall.hour, wall.minute, wall.second);

        /* In a short terminal - a window - the history graphs go, so the
         * frame still fits; in a narrow one, the task table narrows. */
        const int compact = term_rows() < 30;
        const int narrow  = cols < 92;
        int       used_rows = 2;

        /* CPU: a bar now, and a braille history two rows tall. */
        l = 0;
        line[0] = '\0';
        ui_bar(line, sizeof(line), &l, (unsigned)load, cols - 24, load > 800 ? C_RED : load > 400 ? C_YELLOW : C_GREEN);
        term_printf("  " C_BOLD "cpu " C_RESET " %s " C_BOLD "%3lu.%lu%%" C_RESET "\x1b[K\n", line, load / 10, load % 10);
        used_rows++;
        for (int row = 0; row < 2 && !compact; row++, used_rows++) {
            l = 0;
            line[0] = '\0';
            ui_braille(line, sizeof(line), &l, top_load + TOP_HISTORY - 2 * graph, 2 * graph, 1000, 2, row);
            term_printf("        " C_GREEN "%s" C_RESET "\x1b[K\n", line);
        }

        /* Tick jitter history, scaled to its own peak. */
        uint64_t peak = 1;
        for (int i = 0; i < TOP_HISTORY; i++) {
            peak = top_jitter[i] > peak ? top_jitter[i] : peak;
        }
        char a[24];
        term_printf("%s  " C_BOLD "tick" C_RESET C_GREY "  worst error per %lu ms, peak %s" C_RESET "\x1b[K\n",
                    compact ? "" : "\n", interval_ms, ui_duration(a, sizeof(a), peak));
        used_rows += compact ? 1 : 2;
        for (int row = 0; row < 2 && !compact; row++, used_rows++) {
            l = 0;
            line[0] = '\0';
            ui_braille(line, sizeof(line), &l, top_jitter + TOP_HISTORY - 2 * graph, 2 * graph, peak, 2, row);
            term_printf("        " C_MAGENTA "%s" C_RESET "\x1b[K\n", line);
        }

        /* Memory. */
        const uint64_t total = pmm_tracked_count(), used = total - pmm_free_count();
        l = 0;
        line[0] = '\0';
        ui_bar(line, sizeof(line), &l, (unsigned)(used * 1000 / (total ? total : 1)), cols - 34, C_BLUE);
        term_printf("%s  " C_BOLD "mem " C_RESET " %s " C_BOLD "%lu" C_RESET C_GREY " / %lu MiB" C_RESET "\x1b[K\n\n",
                    compact ? "" : "\n", line, used >> 8, total >> 8);
        used_rows += compact ? 2 : 3;

        /* The tasks, with CPU over the last interval. */
        const int bar_w = narrow ? (cols - 64 < 6 ? 6 : cols - 64 > 20 ? 20 : cols - 64) : 20;
        const int wide  = cols >= 84 + (20 - bar_w);
        char      hdr[160];
        ksnprintf(hdr, sizeof(hdr), "  " C_BOLD C_GREY " ID  NAME        PRI  STATE      %-*s       TICKS%s" C_RESET "\x1b[K\n",
                  bar_w + 2, "CPU", wide ? "   SWITCHES" : "");
        term_puts(hdr);
        used_rows++;
        uint64_t cur_ticks[SCHED_SNAPSHOT_MAX];
        uint32_t cur_ids[SCHED_SNAPSHOT_MAX];
        for (int i = 0; i < n; i++) {
            const task_info_t *t    = &tasks[i];
            uint64_t           prev = t->ticks_run;
            for (int k = 0; k < prev_n; k++) {
                if (prev_ids[k] == t->id) {
                    prev = prev_ticks[k];
                }
            }
            const unsigned share = (unsigned)((t->ticks_run - prev) * 1000 / dt);
            cur_ticks[i]         = t->ticks_run;
            cur_ids[i]           = t->id;

            if (used_rows >= term_rows() - 1) {
                continue; /* no room above the key line */
            }
            used_rows++;
            l = 0;
            line[0] = '\0';
            ui_bar(line, sizeof(line), &l, share, bar_w, t->id == 0 ? C_GREY : C_GREEN);
            if (wide) {
                term_printf("  %3u  " C_BOLD "%-10s" C_RESET " %3u  %s%-9s" C_RESET "  %s %3u.%u%%  %9lu  %9lu\x1b[K\n",
                            t->id, t->name, t->prio, state_color(t->state), sched_state_name(t->state), line,
                            share / 10, share % 10, t->ticks_run, t->switches_in);
            } else {
                term_printf("  %3u  " C_BOLD "%-10s" C_RESET " %3u  %s%-9s" C_RESET "  %s %3u.%u%%  %9lu\x1b[K\n",
                            t->id, t->name, t->prio, state_color(t->state), sched_state_name(t->state), line,
                            share / 10, share % 10, t->ticks_run);
            }
        }
        memcpy(prev_ticks, cur_ticks, sizeof(uint64_t) * (size_t)n);
        memcpy(prev_ids, cur_ids, sizeof(uint32_t) * (size_t)n);
        prev_n = n;

        if (narrow) {
            term_printf("\x1b[J\x1b[%d;1H " C_INVERSE " q " C_RESET C_GREY " quit " C_RESET C_INVERSE " s " C_RESET
                        C_GREY " spin " C_RESET C_INVERSE " k " C_RESET C_GREY " kill " C_RESET C_INVERSE " r "
                        C_RESET C_GREY " rt " C_RESET C_INVERSE " + - " C_RESET C_GREY " %lu ms" C_RESET "\x1b[K",
                        term_rows(), interval_ms);
        } else {
            term_printf("\x1b[J\x1b[%d;1H " C_INVERSE " q " C_RESET C_GREY " quit  " C_RESET C_INVERSE " s " C_RESET
                        C_GREY " spawn a spinner  " C_RESET C_INVERSE " k " C_RESET C_GREY " kill spinners  " C_RESET
                        C_INVERSE " r " C_RESET C_GREY " rt on/off  " C_RESET C_INVERSE " + - " C_RESET C_GREY
                        " refresh %lu ms" C_RESET "\x1b[K",
                        term_rows(), interval_ms);
        }

        last_t    = now;
        last_idle = idle;
        last_sw   = sw;

        const uint16_t key = nysh_getkey((int64_t)interval_ms);
        if (key == 'q' || key == 0x1B || key == 0x03) {
            break;
        }
        if (key == 's') {
            sched_create("spin", spin_main, NULL, SCHED_PRIO_BACKGROUND);
        } else if (key == 'k') {
            kill_spinners();
        } else if (key == 'r') {
            if (rt_id >= 0) {
                rt_stop();
            } else {
                rt_start(timer_ms_to_ticks(BENCH_RT_MS));
            }
        } else if (key == '+' && interval_ms > 100) {
            interval_ms -= 100;
        } else if (key == '-' && interval_ms < 2000) {
            interval_ms += 100;
        }
    }
    term_puts("\x1b[?25h\x1b[?1049l");
    return 0;
}

/* -- edf: the same tasks, two policies ---------------------------------------------- */

typedef struct {
    uint64_t          period;   /* ticks */
    uint64_t          work;     /* busy-loop rounds per job */
    uint32_t          prio;
    int               edf;
    volatile uint64_t jobs, missed;
    volatile int      stop, done;
} rtjob_t;

/* The work a job does: the same loop the calibration timed. */
static void spin_rounds(uint64_t rounds, volatile int *stop)
{
    for (uint64_t i = 0; i < rounds && !*stop; i++) {
        __asm__ __volatile__("" ::: "memory");
    }
}

static void rt_job(void *arg)
{
    rtjob_t *j = arg;
    if (j->edf) {
        sched_set_edf(j->period);
    } else {
        sched_set_period(j->period);
    }
    while (!j->stop) {
        j->missed += sched_wait_period(); /* periods that ended before the job did */
        spin_rounds(j->work, &j->stop);
        j->jobs++;
    }
    j->done = 1;
    sched_exit();
}

static void rt_run(rtjob_t *jobs, int n, uint64_t ticks)
{
    for (int i = 0; i < n; i++) {
        jobs[i].jobs = jobs[i].missed = 0;
        jobs[i].stop = jobs[i].done = 0;
        sched_create(jobs[i].edf ? "edf" : "rm", rt_job, &jobs[i], jobs[i].prio);
    }
    nysh_unlock();
    sched_sleep(ticks);
    for (int i = 0; i < n; i++) {
        jobs[i].stop = 1;
    }
    for (int i = 0; i < n; i++) {
        while (!jobs[i].done) {
            sched_sleep(1);
        }
    }
    nysh_lock();
}

static int cmd_edf(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    /* How many rounds of the loop make a millisecond: measured, uninterrupted. */
    uint64_t       rounds = 400000;
    volatile int   never  = 0;
    const uint64_t t0     = rdtsc();
    spin_rounds(rounds, &never);
    const uint64_t cycles = rdtsc() - t0;
    const uint64_t per_ms = cycles > 0 ? rounds * (timer_info()->tsc_hz / 1000) / cycles : rounds;
    /* A: every 5 ticks, 2.0 ms of work. B: every 7 ticks, 3.5 ms. 40% + 50%. */
    rtjob_t jobs[2] = {
        { .period = 5, .work = per_ms * 20 / 10, .prio = SCHED_PRIO_HIGH - 1 },
        { .period = 7, .work = per_ms * 35 / 10, .prio = SCHED_PRIO_HIGH - 2 },
    };
    term_printf(C_BOLD "edf" C_RESET C_GREY ": task A every 5 ms needing 2.0, task B every 7 ms needing 3.5 - "
                "90%% of the CPU; the tick %s" C_RESET "\n",
                timer_info()->tsc_deadline ? "by TSC deadline" : "from the periodic APIC timer");
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 2; i++) {
            jobs[i].edf = pass == 1;
        }
        rt_run(jobs, 2, timer_ms_to_ticks(1500));
        term_printf("  %-34s" C_RESET "A %lu jobs, %s%lu missed" C_RESET "   B %lu jobs, %s%lu missed" C_RESET "\n",
                    pass == 0 ? "fixed priority (rate monotonic)" : C_BOLD "earliest deadline first",
                    jobs[0].jobs, jobs[0].missed ? C_RED : C_GREEN, jobs[0].missed, jobs[1].jobs,
                    jobs[1].missed ? C_RED : C_GREEN, jobs[1].missed);
    }
    term_puts(C_GREY "Fixed priorities guarantee deadlines only up to about 70% of the CPU for two tasks (83% here, "
                     "by Liu and Layland); earliest deadline first, up to 100%." C_RESET "\n");
    return 0;
}

const command_t cmds_sched[] = {
    { "edf",   "",            "fixed priority against earliest deadline first", "scheduler", cmd_edf, NULL, 0 },
    { "ps",    "",            "tasks: priority, state, CPU share, stack",   "scheduler", cmd_ps, NULL, 0 },
    { "top",   "",            "live monitor: CPU, tick jitter, tasks",      "scheduler", cmd_top, NULL, CMD_FULLSCREEN },
    { "spin",  "[n] [prio]",  "start n tasks that never yield",             "scheduler", cmd_spin, NULL, 0 },
    { "rt",    "[ms]|stop",   "a periodic task that measures its wake-ups", "scheduler", cmd_rt, complete_rt, 0 },
    { "kill",  "<id>|spin",   "end a task, or every spinner",               "scheduler", cmd_kill, complete_kill, 0 },
    { "stats", "[reset]",     "latency histograms: min, p50, p99, max",     "scheduler", cmd_stats, complete_stats, 0 },
    { "bench", "[seconds]",   "3 spinners + rt every 5 ms, then the numbers", "scheduler", cmd_bench, NULL, 0 },
    { "sleep", "<ms>",        "sleep, then say how long it really was",     "scheduler", cmd_sleep, NULL, 0 },
};
const int cmds_sched_count = (int)(sizeof(cmds_sched) / sizeof(cmds_sched[0]));
