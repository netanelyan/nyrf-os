/* The scheduler's self-test. In its own file because it only uses the public
 * interface, so it doubles as an example of how to write a task.
 *
 * What is checked is counted in ticks, not in nanoseconds. On QEMU the host
 * decides when a tick arrives, but which task gets it is up to this kernel
 * alone - so these results are exact on any machine. The nanoseconds are
 * printed, not judged. */

#include <kernel/sched.h>
#include <kernel/cpu.h>
#include <kernel/histogram.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#include <stddef.h>

static volatile int stop;

static void test_fatal(const char *why, uint64_t value)
{
    serial_printf("[sched] FATAL: self-test: %s (%u)\n", why, value);
    cpu_halt_forever();
}

/* Ends the test tasks and waits until idle has freed them. */
static void finish_tasks(uint32_t expected)
{
    stop = 1;
    for (int i = 0; sched_task_count() != expected; i++) {
        if (i == 1000) {
            test_fatal("tasks did not end", sched_task_count());
        }
        sched_sleep(1);
    }
    stop = 0;
}

/* -- sharing the CPU, and keeping registers apart --------------------------- */

#define SPINNERS    3
#define SHARE_TICKS 600
#define BEAT_PERIOD 10

typedef struct {
    uint64_t     seed;
    uint64_t     ticks;
    volatile int corrupted;
} spinner_t;

/* Fills the registers with values only this task uses, spins long enough to be
 * interrupted in the middle, and checks that they are still there. A switch
 * that forgot a register, or restored another task's, is caught here instead
 * of as an unexplainable bug much later. Returns 0 if all are intact. */
static uint64_t check_registers(uint64_t seed)
{
    __asm__ __volatile__(
        "lea  1(%%rax), %%rbx\n\t"  "lea  2(%%rax), %%rdx\n\t"
        "lea  3(%%rax), %%rsi\n\t"  "lea  4(%%rax), %%rdi\n\t"
        "lea  5(%%rax), %%r8\n\t"   "lea  6(%%rax), %%r9\n\t"
        "lea  7(%%rax), %%r10\n\t"  "lea  8(%%rax), %%r11\n\t"
        "lea  9(%%rax), %%r12\n\t"  "lea 10(%%rax), %%r13\n\t"
        "lea 11(%%rax), %%r14\n\t"  "lea 12(%%rax), %%r15\n\t"
        "mov $20000, %%ecx\n\t"
        "1: dec %%rcx\n\t"
        "jnz 1b\n\t"
        /* RCX is 0 here. Each difference should be 0 too; OR collects any
         * that is not. */
        "sub %%rax, %%rbx\n\t sub  $1, %%rbx\n\t or %%rbx, %%rcx\n\t"
        "sub %%rax, %%rdx\n\t sub  $2, %%rdx\n\t or %%rdx, %%rcx\n\t"
        "sub %%rax, %%rsi\n\t sub  $3, %%rsi\n\t or %%rsi, %%rcx\n\t"
        "sub %%rax, %%rdi\n\t sub  $4, %%rdi\n\t or %%rdi, %%rcx\n\t"
        "sub %%rax, %%r8\n\t  sub  $5, %%r8\n\t  or %%r8,  %%rcx\n\t"
        "sub %%rax, %%r9\n\t  sub  $6, %%r9\n\t  or %%r9,  %%rcx\n\t"
        "sub %%rax, %%r10\n\t sub  $7, %%r10\n\t or %%r10, %%rcx\n\t"
        "sub %%rax, %%r11\n\t sub  $8, %%r11\n\t or %%r11, %%rcx\n\t"
        "sub %%rax, %%r12\n\t sub  $9, %%r12\n\t or %%r12, %%rcx\n\t"
        "sub %%rax, %%r13\n\t sub $10, %%r13\n\t or %%r13, %%rcx\n\t"
        "sub %%rax, %%r14\n\t sub $11, %%r14\n\t or %%r14, %%rcx\n\t"
        "sub %%rax, %%r15\n\t sub $12, %%r15\n\t or %%r15, %%rcx\n\t"
        "mov %%rcx, %%rax\n\t"
        : "+a"(seed)
        :
        : "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12",
          "r13", "r14", "r15", "cc");
    return seed;
}

static void spinner(void *arg)
{
    spinner_t *s = arg;

    while (!stop) {
        if (check_registers(s->seed) != 0) {
            s->corrupted = 1;
        }
    }
    s->ticks = sched_ticks_used();
}

static uint64_t    beats;
static uint64_t    beats_missed;
static histogram_t beat_latency; /* from the tick to the task it released */

/* The shape every periodic task has, and the game loop will have. */
static void beat(void *arg)
{
    (void)arg;
    sched_set_period(BEAT_PERIOD);
    while (!stop) {
        beats_missed += sched_wait_period();
        hist_record(&beat_latency, rdtsc() - timer_tick_tsc());
        beats++;
    }
}

/* One try at sharing: 1 if the three got equal time and the periodic task
 * every release. A register lost across a switch is fatal at once - that is
 * a broken switch, not a late tick. */
static int sharing_once(void)
{
    static spinner_t s[SPINNERS];
    const uint32_t   tasks = sched_task_count();

    memset(s, 0, sizeof(s));
    beats        = 0;
    beats_missed = 0;
    hist_reset(&beat_latency);
    timer_stats_reset();
    for (int i = 0; i < SPINNERS; i++) {
        s[i].seed = 0x1111111111111111ULL * (uint64_t)(i + 1);
        if (sched_create("spinner", spinner, &s[i], SCHED_PRIO_LOW) < 0) {
            test_fatal("no memory for a task", (uint64_t)i);
        }
    }
    if (sched_create("beat", beat, NULL, SCHED_PRIO_HIGH) < 0) {
        test_fatal("no memory for a task", SPINNERS);
    }
    sched_sleep(SHARE_TICKS);
    finish_tasks(tasks);

    uint64_t least = UINT64_MAX, most = 0;
    for (int i = 0; i < SPINNERS; i++) {
        if (s[i].corrupted) {
            test_fatal("registers changed across a switch, in task", (uint64_t)i);
        }
        least = (s[i].ticks < least) ? s[i].ticks : least;
        most  = (s[i].ticks > most) ? s[i].ticks : most;
    }
    serial_printf("[sched] self-test: 3 equal tasks shared %u ticks as %u + %u + %u, registers intact\n",
                  (uint64_t)SHARE_TICKS, s[0].ticks, s[1].ticks, s[2].ticks);
    serial_printf("[sched] self-test: %u releases every %u ticks over them, %u missed, "
                  "running %u ns after the tick (p99 %u, max %u)\n",
                  beats, (uint64_t)BEAT_PERIOD, beats_missed,
                  timer_cycles_to_ns(hist_percentile(&beat_latency, 50)),
                  timer_cycles_to_ns(hist_percentile(&beat_latency, 99)),
                  timer_cycles_to_ns(beat_latency.max));
    /* Round robin gives each the same to a tick or two; a host that runs this
     * machine late now and then can hand one a few more, so 1% on top. */
    const int fair    = most - least <= 2 + SHARE_TICKS / 100;
    const int on_time = beats_missed == 0 && beats >= SHARE_TICKS / BEAT_PERIOD - 1;
    if (!fair) {
        serial_printf("[sched] sharing: the equal tasks were %u ticks apart\n", most - least);
    }
    if (!on_time) {
        serial_printf("[sched] sharing: the periodic task missed %u of its releases\n", beats_missed);
    }
    return fair && on_time;
}

static void test_sharing(void)
{
    /* As with the deadline below: a host running this machine late, or an
     * SMI on a real one, can spoil one try - a fault in the scheduler spoils
     * every one. Three tries, then fatal. Under icount the first is it. */
    for (int tries = 1; !sharing_once(); tries++) {
        if (tries == 3) {
            test_fatal("equal tasks did not get equal time, or the periodic task its releases, three times", 3);
        }
        serial_printf("[sched] sharing try %u came out uneven: once more\n", (uint64_t)tries);
    }
    timer_stats_report("load");
}

/* -- deadlines -------------------------------------------------------------- */

/* 1 if it came out right. */
static int deadline_once(uint64_t *on_time, uint64_t *late, uint64_t *phase)
{
    const uint64_t start = timer_ticks();

    sched_set_period(5);
    *on_time = sched_wait_period();

    /* Seven ticks of work in a period of five: the boundary at 10 passes, and
     * the next one ahead is at 15. */
    const uint64_t busy_until = timer_ticks() + 7;
    while (timer_ticks() < busy_until) {
        __asm__ __volatile__("pause");
    }
    *late  = sched_wait_period();
    *phase = timer_ticks() - start;
    return *on_time == 0 && *late == 1 && *phase == 15;
}

static void test_deadline(void)
{
    /* A host that runs this machine a tick late now and then - or a real one
     * that an SMI takes away from - can make one try come out a tick out.
     * A fault in the accounting does it every time: three tries, then fatal.
     * Under icount (make check) time is exact, and the first try is it. */
    uint64_t on_time = 0, late = 0, phase = 0;
    int      tries   = 1;
    while (!deadline_once(&on_time, &late, &phase)) {
        serial_printf("[sched] deadline try %u: on time=%u late=%u phase=%u\n", (uint64_t)tries, on_time, late, phase);
        if (++tries > 3) {
            test_fatal("deadline accounting is wrong", late);
        }
    }
    serial_puts("[sched] self-test: a deadline overrun was reported, and the period kept its phase\n");
}

/* -- the cost of a switch --------------------------------------------------- */

#define MANY_TASKS   32
#define SWITCH_TICKS 50

static volatile uint64_t switch_start;
static histogram_t       switch_hist;

/* All of these have the same priority, so a yield always goes to the next one.
 * Each finishes the measurement its predecessor started: from just before the
 * int, through saving, choosing and restoring, to the first instruction after
 * it in a different task. */
static void switcher(void *arg)
{
    (void)arg;
    while (!stop) {
        switch_start = rdtsc();
        sched_yield();
        hist_record(&switch_hist, rdtsc() - switch_start);
    }
}

/* The median cost with n tasks ready, in cycles. */
static uint64_t measure_switch(uint32_t n)
{
    const uint32_t tasks = sched_task_count();

    hist_reset(&switch_hist);
    for (uint32_t i = 0; i < n; i++) {
        if (sched_create("switcher", switcher, NULL, SCHED_PRIO_LOW) < 0) {
            test_fatal("no memory for a task", i);
        }
    }
    sched_sleep(SWITCH_TICKS);
    finish_tasks(tasks);

    const uint64_t median = hist_percentile(&switch_hist, 50);
    serial_printf("[sched] self-test: switch with %u tasks ready: median %u ns, p99 %u ns, %u samples\n",
                  (uint64_t)n, timer_cycles_to_ns(median),
                  timer_cycles_to_ns(hist_percentile(&switch_hist, 99)), switch_hist.count);
    return median;
}

void sched_self_test(void)
{
    test_sharing();
    test_deadline();

    const uint64_t free_before = pmm_free_count();
    const uint64_t few         = measure_switch(2);
    const uint64_t many        = measure_switch(MANY_TASKS);

    /* Sixteen times the tasks. A scheduler that searches a list would be many
     * times slower; twice leaves room for cache misses and a noisy host. */
    if (many > 2 * few) {
        test_fatal("a switch costs more with more tasks, in cycles", many);
    }

    /* 34 stacks of 4 pages came and went. A few pages may stay behind in the
     * heap's size classes and page tables, but not a hundred. */
    const uint64_t free_after = pmm_free_count();
    if (free_after + 8 < free_before) {
        test_fatal("ended tasks were not freed, pages", free_before - free_after);
    }

    serial_printf("[sched] self-test passed; interrupts closed for at most %u ns in the scheduler\n",
                  timer_cycles_to_ns(sched_longest_section()));
}
