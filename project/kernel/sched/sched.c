/* The scheduler. See include/kernel/sched.h for the policy and the locking
 * rule, and kernel/arch/x86_64/isr.asm for the instruction that actually
 * switches. */

#include <kernel/sched.h>
#include <kernel/clock.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/serial.h>

/* The bottom word of every task stack. A stack that grows down far enough to
 * overwrite it has overflowed, and is caught the next time the task is
 * switched out. Without paging of our own there is no guard page to fault
 * on, so this is the cheapest detection there is: one compare per switch. */
#define STACK_CANARY 0x6E7972665F535450ULL /* "PTS_frny", "nyrf_STP" backwards */

/* Every other word of a fresh stack, so that the high-water mark can be
 * found later by looking for the first word that is no longer this. */
#define STACK_FILL   0x5A5A5A5A5A5A5A5AULL

#define STACK_WORDS  (SCHED_STACK_SIZE / sizeof(uint64_t))

/* RFLAGS for a new task: IF set, so it starts with interrupts enabled, and
 * bit 1, which is reserved and always reads as one. */
#define RFLAGS_INITIAL (RFLAGS_IF | 0x2)

typedef struct task {
    /* The task's saved state while it is not running: a pointer into its own
     * stack, where isr.asm left the interrupt frame. Meaningless while it
     * runs. */
    interrupt_frame_t *frame;

    struct task *next;        /* ready queue or wait queue: never both */
    struct task *sleep_next;  /* sleep queue, independent of the above */
    waitq_t     *waitq;       /* the wait queue it is on, if blocked */
    uint64_t     wake_tick;   /* while on the sleep queue */

    uint64_t ticks_run;
    uint64_t switches_in;
    uint64_t spawn_tick;
    uint64_t *stack;          /* lowest word; NULL for idle (boot stack) */

    uint32_t id;
    uint32_t slice;           /* ticks left before round robin may rotate it */
    uint8_t  prio;
    uint8_t  state;
    uint8_t  on_sleepq;
    uint8_t  woken;           /* sched_wait(): 1 = woken, 0 = timed out */
    char     name[16];
} task_t;

/* Fixed storage for everything: no allocation anywhere in the scheduler, so
 * creating a task takes the same time on the hundredth boot-minute as on the
 * first, and nothing here can fail for lack of memory. Slot 0 is the idle
 * task, which runs on the boot stack, so the stack pool is one shorter. */
static task_t   tasks[SCHED_MAX_TASKS];
static uint64_t stacks[SCHED_MAX_TASKS - 1][STACK_WORDS] __attribute__((aligned(16)));

static task_t *current;
static task_t *idle;

/* The O(1) part. ready[p] is a FIFO of ready tasks at priority p, and bit p
 * of ready_mask is set exactly when ready[p] is non-empty. */
static struct {
    task_t *head;
    task_t *tail;
} ready[SCHED_PRIORITIES];
static uint32_t ready_mask;

_Static_assert(SCHED_PRIORITIES <= 32, "ready_mask is a uint32_t");

/* Sleeping tasks, sorted by wake_tick, so the tick handler only ever looks at
 * the head. Insertion is a walk, but it happens in the sleeping task's own
 * time, not in the interrupt handler's - and it is bounded by
 * SCHED_MAX_TASKS. */
static task_t *sleepq;

/* Set by anything that changes who should be running; consumed by
 * sched_maybe_switch(). volatile because the yield handler sets it and task
 * code polls it in preempt_point(). */
static volatile int need_resched;
static int          started;

static uint32_t next_id = 1;
static uint64_t switch_count;

__attribute__((noreturn)) static void sched_fatal(const char *what, const char *task)
{
    serial_panic(); /* the queued output, then this, straight to the wire */
    serial_printf("\n[sched] FATAL: %s (task '%s')\n", what, task);
    cpu_halt_forever();
}

/* -- queues --------------------------------------------------------------- */

static void ready_push(task_t *t)
{
    t->next = NULL;
    if (ready[t->prio].tail != NULL) {
        ready[t->prio].tail->next = t;
    } else {
        ready[t->prio].head = t;
    }
    ready[t->prio].tail = t;
    ready_mask |= 1u << t->prio;
}

static int highest_ready_prio(void)
{
    /* bsr: the index of the highest set bit, in one instruction. This line
     * is the "chosen in bounded time" of the research document. */
    return 31 - __builtin_clz(ready_mask);
}

static task_t *ready_pop(void)
{
    if (ready_mask == 0) {
        return NULL;
    }
    const int p = highest_ready_prio();
    task_t   *t = ready[p].head;

    ready[p].head = t->next;
    if (ready[p].head == NULL) {
        ready[p].tail = NULL;
        ready_mask &= ~(1u << p);
    }
    t->next = NULL;
    return t;
}

/* Only `kill` needs to take a task out of the middle of a queue, so only
 * `kill` pays for the walk. */
static void ready_remove(task_t *t)
{
    task_t *prev = NULL;
    for (task_t *it = ready[t->prio].head; it != NULL; prev = it, it = it->next) {
        if (it == t) {
            if (prev != NULL) {
                prev->next = t->next;
            } else {
                ready[t->prio].head = t->next;
            }
            if (ready[t->prio].tail == t) {
                ready[t->prio].tail = prev;
            }
            if (ready[t->prio].head == NULL) {
                ready_mask &= ~(1u << t->prio);
            }
            t->next = NULL;
            return;
        }
    }
}

static void sleepq_insert(task_t *t)
{
    /* <= keeps tasks with the same deadline in the order they went to sleep. */
    task_t **pp = &sleepq;
    while (*pp != NULL && (*pp)->wake_tick <= t->wake_tick) {
        pp = &(*pp)->sleep_next;
    }
    t->sleep_next = *pp;
    *pp           = t;
    t->on_sleepq  = 1;
}

static void sleepq_remove(task_t *t)
{
    for (task_t **pp = &sleepq; *pp != NULL; pp = &(*pp)->sleep_next) {
        if (*pp == t) {
            *pp = t->sleep_next;
            break;
        }
    }
    t->sleep_next = NULL;
    t->on_sleepq  = 0;
}

static void waitq_push(waitq_t *q, task_t *t)
{
    t->next = NULL;
    if (q->tail != NULL) {
        q->tail->next = t;
    } else {
        q->head = t;
    }
    q->tail = t;
}

static void waitq_remove(waitq_t *q, task_t *t)
{
    task_t *prev = NULL;
    for (task_t *it = q->head; it != NULL; prev = it, it = it->next) {
        if (it == t) {
            if (prev != NULL) {
                prev->next = t->next;
            } else {
                q->head = t->next;
            }
            if (q->tail == t) {
                q->tail = prev;
            }
            t->next = NULL;
            return;
        }
    }
}

/* From sleeping or blocked to ready. A task woken at a higher priority than
 * the running one preempts it at the end of the current interrupt - or, if
 * this runs in task context, at the next preempt_point(). */
static void make_ready(task_t *t, int woken)
{
    if (t->waitq != NULL) {
        waitq_remove(t->waitq, t);
        t->waitq = NULL;
    }
    if (t->on_sleepq) {
        sleepq_remove(t);
    }
    t->woken = (uint8_t)woken;
    t->state = TASK_READY;
    ready_push(t);

    if (t->prio > current->prio) {
        need_resched = 1;
    }
}

/* -- the switch ----------------------------------------------------------- */

/* Raises the yield vector. The interrupt gate saves this task exactly as a
 * timer interrupt would, and irq_dispatch() then switches away from it. When
 * the task is next resumed, iretq lands on the instruction after this one,
 * with RFLAGS - and so the interrupt flag - as it was here. */
void sched_yield(void)
{
    __asm__ __volatile__("int %0" : : "i"(IDT_VECTOR_YIELD) : "memory");
}

static void yield_handler(interrupt_frame_t *frame)
{
    (void)frame;
    need_resched = 1;
}

/* Re-enables interrupts, and if the critical section just left made a more
 * urgent task ready, gives it the CPU now rather than at the next tick. */
static void preempt_point(uint64_t flags)
{
    irq_restore(flags);
    if (need_resched && started && (flags & RFLAGS_IF)) {
        sched_yield();
    }
}

interrupt_frame_t *sched_maybe_switch(interrupt_frame_t *frame)
{
    if (!need_resched || !started) {
        return frame;
    }
    need_resched = 0;

    task_t *prev = current;
    prev->frame  = frame;

    if (prev->stack != NULL && prev->stack[0] != STACK_CANARY) {
        sched_fatal("stack overflow", prev->name);
    }

    /* A task that was preempted or yielded goes to the back of its level -
     * that is the round robin. One that is sleeping, blocked or dead is
     * already wherever it belongs and is not queued. Idle is never queued:
     * it is what runs when the queues are empty. */
    if (prev->state == TASK_RUNNING) {
        prev->state = TASK_READY;
        if (prev != idle) {
            ready_push(prev);
        }
    }

    task_t *next = ready_pop();
    if (next == NULL) {
        next = idle;
    }

    /* A dead task's stack is still the one this code is running on, and will
     * stay so until isr.asm loads next->frame into RSP. Marking the slot free
     * here is still safe: interrupts are off, so nothing can reuse it in
     * between. */
    if (prev->state == TASK_DEAD) {
        prev->state = TASK_FREE;
    }

    next->state = TASK_RUNNING;
    next->slice = SCHED_SLICE_TICKS;
    if (next != prev) {
        next->switches_in++;
        switch_count++;
    }

    /* Keeping the interrupts-off measurement honest across the switch (see
     * irq_save() in cpu.h). A frame saved with IF clear is a task that
     * blocked inside a critical section: its section ends here, as the CPU
     * leaves it. A task resumed with IF clear re-enters one, which starts
     * here and ends at its own irq_restore(). Hardware interrupts only ever
     * arrive with IF set, so these are always the sched_wait() / sleep case. */
    if (!(frame->rflags & RFLAGS_IF) || !(next->frame->rflags & RFLAGS_IF)) {
        const uint64_t now = rdtsc();
        if (!(frame->rflags & RFLAGS_IF) && now - cpu_irqoff_start > cpu_irqoff_max) {
            cpu_irqoff_max = now - cpu_irqoff_start;
        }
        if (!(next->frame->rflags & RFLAGS_IF)) {
            cpu_irqoff_start = now;
        }
    }

    current = next;
    return next->frame;
}

void sched_tick(uint64_t now)
{
    /* The timeline can advance by more than one when the clock catches up
     * on ticks that never arrived (see clock_tick()); the task that was
     * running is charged for all of them, so CPU shares still add up to
     * the time that passed. */
    static uint64_t last_now;
    current->ticks_run += now > last_now ? now - last_now : 1;
    last_now = now;

    while (sleepq != NULL && sleepq->wake_tick <= now) {
        make_ready(sleepq, 0);
    }

    if (current == idle) {
        if (ready_mask != 0) {
            need_resched = 1;
        }
        return;
    }

    if (current->slice > 0) {
        current->slice--;
    }
    if (current->slice == 0) {
        /* Only rotate if someone at the same level or above is waiting. If
         * not, the task simply gets a fresh slice, and no switch is paid
         * for. */
        if (ready_mask != 0 && highest_ready_prio() >= current->prio) {
            need_resched = 1;
        } else {
            current->slice = SCHED_SLICE_TICKS;
        }
    }
}

/* -- tasks ---------------------------------------------------------------- */

/* Where every task begins: its first iretq lands here with entry and arg in
 * RDI and RSI, exactly where System V puts the first two arguments. Returning
 * from entry is how a task ends. */
__attribute__((noreturn)) static void task_entry(void (*entry)(void *), void *arg)
{
    entry(arg);
    sched_exit();
}

static task_t *find_task(uint32_t id)
{
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state != TASK_FREE && tasks[i].id == id) {
            return &tasks[i];
        }
    }
    return NULL;
}

int sched_spawn(const char *name, uint8_t prio, void (*entry)(void *), void *arg)
{
    if (prio == PRIO_IDLE) {
        prio = 1;
    }
    if (prio >= SCHED_PRIORITIES) {
        prio = SCHED_PRIORITIES - 1;
    }

    /* Claim a slot, then prepare it with interrupts on: filling 16 KiB is
     * the slowest thing here, and would otherwise be the longest
     * interrupts-off section in the kernel. TASK_NEW keeps the slot from
     * being claimed twice, killed, or scheduled while it is half built. */
    uint64_t flags = irq_save();

    int slot = -1;
    for (int i = 1; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == TASK_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        irq_restore(flags);
        return -1;
    }
    tasks[slot].state = TASK_NEW;
    tasks[slot].id    = UINT32_MAX; /* the old ID must not find this slot */
    irq_restore(flags);

    task_t   *t     = &tasks[slot];
    uint64_t *stack = stacks[slot - 1];

    for (uint64_t w = 0; w < STACK_WORDS; w++) {
        stack[w] = STACK_FILL;
    }
    stack[0] = STACK_CANARY;

    /* The first frame, built by hand to look exactly like one isr.asm would
     * have left had this task been interrupted on its first instruction.
     *
     * The top word is a zero "return address", so a debugger walking the
     * stack stops cleanly, and the RSP handed to the task points at it. That
     * leaves RSP 8 bytes below a 16-byte boundary on entry to task_entry -
     * precisely what a call instruction would have done, and what System V
     * requires of every function's first instruction. */
    uint64_t *top = stack + STACK_WORDS;
    top[-1]       = 0;

    interrupt_frame_t *f = (interrupt_frame_t *)(top - 2) - 1;
    __builtin_memset(f, 0, sizeof(*f));
    f->rip    = (uint64_t)(uintptr_t)task_entry;
    f->cs     = GDT_SEL_KERNEL_CODE;
    f->rflags = RFLAGS_INITIAL;
    f->rsp    = (uint64_t)(uintptr_t)(top - 1);
    f->ss     = GDT_SEL_KERNEL_DATA;
    f->rdi    = (uint64_t)(uintptr_t)entry;
    f->rsi    = (uint64_t)(uintptr_t)arg;

    flags = irq_save();

    t->frame       = f;
    t->next        = NULL;
    t->sleep_next  = NULL;
    t->waitq       = NULL;
    t->on_sleepq   = 0;
    t->wake_tick   = 0;
    t->ticks_run   = 0;
    t->switches_in = 0;
    t->spawn_tick  = clock_ticks();
    t->stack       = stack;
    t->id          = next_id++;
    t->prio        = prio;
    t->slice       = SCHED_SLICE_TICKS;
    t->woken       = 0;

    int n = 0;
    for (; name[n] != '\0' && n < (int)sizeof(t->name) - 1; n++) {
        t->name[n] = name[n];
    }
    t->name[n] = '\0';

    t->state = TASK_READY;
    ready_push(t);
    if (current != NULL && t->prio > current->prio) {
        need_resched = 1;
    }

    const uint32_t id = t->id;
    irq_restore(flags);

    serial_printf("[sched] spawned task %u '%s' at priority %u\n",
                  (uint64_t)id, t->name, (uint64_t)prio);

    preempt_point(irq_save());
    return (int)id;
}

__attribute__((noreturn)) void sched_exit(void)
{
    (void)irq_save();
    current->state = TASK_DEAD;
    sched_yield();

    /* The scheduler never resumes a dead task. */
    sched_fatal("a dead task was resumed", current->name);
}

int sched_kill(uint32_t id)
{
    uint64_t flags = irq_save();
    task_t  *t     = find_task(id);

    if (t == NULL || t == idle || t == current || t->state == TASK_DEAD ||
        t->state == TASK_NEW) {
        irq_restore(flags);
        return -1;
    }

    switch (t->state) {
    case TASK_READY:
        ready_remove(t);
        break;
    case TASK_SLEEPING:
        sleepq_remove(t);
        break;
    case TASK_BLOCKED:
        waitq_remove(t->waitq, t);
        t->waitq = NULL;
        if (t->on_sleepq) {
            sleepq_remove(t);
        }
        break;
    default:
        break;
    }
    t->state = TASK_FREE;

    irq_restore(flags);
    return 0;
}

/* -- waiting -------------------------------------------------------------- */

static void require_started(const char *what)
{
    if (!started) {
        sched_fatal(what, "boot");
    }
}

void sched_sleep_until(uint64_t tick)
{
    require_started("sleep before sched_start");

    const uint64_t flags = irq_save();
    if (tick > clock_ticks()) {
        current->wake_tick = tick;
        current->state     = TASK_SLEEPING;
        sleepq_insert(current);
        sched_yield();
    }
    irq_restore(flags);
}

void sched_sleep_ticks(uint64_t n)
{
    sched_sleep_until(clock_ticks() + n);
}

int sched_wait(waitq_t *q, uint64_t timeout_ticks)
{
    require_started("wait before sched_start");

    current->state = TASK_BLOCKED;
    current->waitq = q;
    waitq_push(q, current);
    if (timeout_ticks != 0) {
        current->wake_tick = clock_ticks() + timeout_ticks;
        sleepq_insert(current);
    }

    sched_yield();
    return current->woken;
}

void sched_wake_all(waitq_t *q)
{
    const uint64_t flags = irq_save();
    while (q->head != NULL) {
        make_ready(q->head, 1);
    }
    preempt_point(flags);
}

/* -- start-up ------------------------------------------------------------- */

void sched_init(void)
{
    idle        = &tasks[0];
    idle->id    = 0;
    idle->prio  = PRIO_IDLE;
    idle->state = TASK_RUNNING;
    idle->stack = NULL;
    __builtin_memcpy(idle->name, "idle", 5);

    current = idle;
    idt_register(IDT_VECTOR_YIELD, yield_handler);

    serial_printf("[sched] %u priorities, %u task slots, %u KiB stacks, %u-tick slices\n",
                  (uint64_t)SCHED_PRIORITIES, (uint64_t)SCHED_MAX_TASKS,
                  (uint64_t)(SCHED_STACK_SIZE / 1024), (uint64_t)SCHED_SLICE_TICKS);
}

void sched_start(void)
{
    started      = 1;
    need_resched = (ready_mask != 0);

    serial_puts("[sched] starting: interrupts on, kernel_main is now the idle task\n");

    __asm__ __volatile__("sti" : : : "memory");
    if (need_resched) {
        sched_yield();
    }
}

/* -- introspection -------------------------------------------------------- */

static uint32_t stack_high_water(const task_t *t)
{
    if (t->stack == NULL) {
        return 0;
    }
    uint64_t w = 1;
    while (w < STACK_WORDS && t->stack[w] == STACK_FILL) {
        w++;
    }
    return (uint32_t)((STACK_WORDS - w) * sizeof(uint64_t));
}

int sched_snapshot(task_info_t *out, int max)
{
    const uint64_t flags = irq_save();
    int            n     = 0;

    for (int i = 0; i < SCHED_MAX_TASKS && n < max; i++) {
        const task_t *t = &tasks[i];
        if (t->state == TASK_FREE) {
            continue;
        }
        out[n].id          = t->id;
        out[n].prio        = t->prio;
        out[n].state       = t->state;
        out[n].ticks_run   = t->ticks_run;
        out[n].switches_in = t->switches_in;
        out[n].spawn_tick  = t->spawn_tick;
        out[n].stack_used  = 0;
        __builtin_memcpy(out[n].name, t->name, sizeof(out[n].name));
        n++;
    }
    irq_restore(flags);

    /* The stack scan reads up to 16 KiB per task, so it runs with interrupts
     * on. A stale answer by a few words is harmless here. */
    for (int k = 0, i = 0; i < SCHED_MAX_TASKS && k < n; i++) {
        if (tasks[i].state != TASK_FREE && tasks[i].id == out[k].id) {
            out[k++].stack_used = stack_high_water(&tasks[i]);
        }
    }
    return n;
}

int sched_running(void)
{
    return started;
}

const char *sched_current_name(void)
{
    return current != NULL ? current->name : "boot";
}

uint32_t sched_current_id(void)
{
    return current != NULL ? current->id : 0;
}

int sched_task_alive(uint32_t id)
{
    const uint64_t flags = irq_save();
    const int      alive = find_task(id) != NULL;
    irq_restore(flags);
    return alive;
}

uint64_t sched_switch_count(void)
{
    return switch_count;
}

uint64_t sched_idle_ticks(void)
{
    return idle != NULL ? idle->ticks_run : 0;
}

const char *sched_state_name(uint8_t state)
{
    static const char *const names[] = {
        "free", "ready", "running", "sleeping", "blocked", "dead", "new",
    };
    return state < sizeof(names) / sizeof(names[0]) ? names[state] : "?";
}
