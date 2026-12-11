/* Fixed-priority preemptive scheduler. See include/kernel/sched.h for the
 * rule it applies.
 *
 * How a switch works. Every interrupt already saves the complete state of what
 * it interrupted as an interrupt_frame_t on the current stack, and restores it
 * on the way out. Switching tasks is therefore only this: remember where the
 * frame of the old task is, and let the way out restore a different one.
 * There is one path for being preempted and for giving up the CPU voluntarily,
 * and a new task is started by building the frame it would have had if it had
 * been interrupted just before its first instruction.
 *
 * No floating point state is saved, because the kernel is compiled without it.
 */

#include <kernel/sched.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/heap.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>

/* 16 bytes short of four pages, because the heap puts a header of that size in
 * front: the block is then exactly four pages. The page below it is unmapped,
 * being the guard page of the block before. A task that overflows its stack
 * hits that page, cannot push the page fault's own frame either, and ends in
 * the double fault handler, which has its own stack (kernel/tss.h). */
#define STACK_SIZE (4 * 4096 - 16)

typedef enum {
    TASK_READY,
    TASK_RUNNING,
    TASK_SLEEPING,
    TASK_DEAD,
} task_state_t;

typedef struct task {
    interrupt_frame_t *frame;      /* where it stopped; stale while running  */
    struct task       *next;       /* in whichever one queue it is in        */
    task_state_t       state;
    uint32_t           priority;
    uint64_t           wake_tick;  /* while sleeping                         */
    uint64_t           period;     /* 0: not periodic                        */
    uint64_t           deadline;   /* the tick its current period ends at    */
    uint64_t           ticks_used;
    void              *stack;      /* NULL for main, which runs on the boot stack */
    const char        *name;
} task_t;

/* First in, first out. A task is in at most one queue at a time, so one link
 * in the task is enough and queueing never allocates. */
typedef struct {
    task_t *head;
    task_t *tail;
} queue_t;

static queue_t  ready[SCHED_PRIORITIES];
static uint32_t ready_mask;            /* bit p set: ready[p] is not empty */

/* Sleepers, by the tick they wake at modulo the number of slots. A tick looks
 * into one slot only, so tasks due at other times cost it nothing; the ones
 * that share a slot because they are exactly 256 ticks apart are put back. */
#define WHEEL_SLOTS 256
static queue_t wheel[WHEEL_SLOTS];

static queue_t dead;                   /* waiting for idle to free them    */

static task_t  main_task;
static task_t *current;                /* NULL until sched_init()          */

static volatile int      resched;      /* a switch is wanted               */
static volatile uint32_t preempt_off;  /* nesting depth of preempt_disable */

static volatile uint32_t task_count;   /* created and not yet freed        */

static void sched_fatal(const char *why, const char *name)
{
    serial_printf("[sched] FATAL: %s (task %s)\n", why, name);
    cpu_halt_forever();
}

/* -- sections with interrupts closed -----------------------------------------
 *
 * The tick handler changes the queues, so a task that touches them keeps it
 * out with cli. Every cycle spent like that can delay a tick, which makes
 * these sections a source of the very jitter this kernel is measured on. So
 * their length is recorded rather than assumed to be short. */
typedef struct {
    uint64_t flags;
    uint64_t since;
} section_t;

static uint64_t longest_section;

static section_t section_enter(void)
{
    section_t s;
    s.flags = irq_save();
    s.since = rdtsc();
    return s;
}

static void section_measure(const section_t *s)
{
    const uint64_t cycles = rdtsc() - s->since;
    if (cycles > longest_section) {
        longest_section = cycles;
    }
}

static void section_leave(const section_t *s)
{
    section_measure(s);
    irq_restore(s->flags);
}

/* -- queues: interrupts must be closed around all of these ------------------ */

static void queue_push(queue_t *q, task_t *t)
{
    t->next = NULL;
    if (q->head == NULL) {
        q->head = t;
    } else {
        q->tail->next = t;
    }
    q->tail = t;
}

static task_t *queue_pop(queue_t *q)
{
    task_t *t = q->head;
    if (t != NULL) {
        q->head = t->next;
    }
    return t;
}

static void make_ready(task_t *t)
{
    t->state = TASK_READY;
    queue_push(&ready[t->priority], t);
    ready_mask |= 1u << t->priority;
}

/* The same few instructions whether two tasks are ready or two hundred. The
 * mask is never 0 here, because the idle task is always ready or running. */
static task_t *pick_next(void)
{
    const uint32_t p = 31u - (uint32_t)__builtin_clz(ready_mask);
    task_t        *t = queue_pop(&ready[p]);

    if (ready[p].head == NULL) {
        ready_mask &= ~(1u << p);
    }
    return t;
}

/* -- the switch ------------------------------------------------------------- */

void sched_tick(void)
{
    if (current == NULL) {
        return;
    }
    current->ticks_used++;

    const uint64_t now  = timer_ticks();
    queue_t       *slot = &wheel[now % WHEEL_SLOTS];
    queue_t        due  = *slot;
    task_t        *t;

    slot->head = NULL;
    while ((t = queue_pop(&due)) != NULL) {
        if (t->wake_tick == now) {
            make_ready(t);
        } else {
            queue_push(slot, t);
        }
    }

    /* Always, even if nothing woke up: it is how tasks of equal priority take
     * turns. When there is nobody else, the same task is picked again. */
    resched = 1;
}

interrupt_frame_t *sched_switch(interrupt_frame_t *frame)
{
    if (!resched || preempt_off != 0) {
        return frame;
    }
    resched = 0;

    current->frame = frame;
    if (current->state == TASK_RUNNING) {
        make_ready(current);
    }
    current        = pick_next();
    current->state = TASK_RUNNING;
    return current->frame;
}

static void yield_handler(interrupt_frame_t *frame)
{
    /* No EOI: this came from an int instruction, not through the APIC. */
    (void)frame;
    resched = 1;
}

void sched_yield(void)
{
    __asm__ __volatile__("int %0" : : "i"(SCHED_VECTOR_YIELD) : "memory");
}

void sched_preempt_disable(void)
{
    preempt_off++;
    __asm__ __volatile__("" : : : "memory");
}

void sched_preempt_enable(void)
{
    __asm__ __volatile__("" : : : "memory");
    preempt_off--;

    /* A switch that was wanted meanwhile happens now. Not with interrupts
     * closed: then the caller is itself in the middle of something that must
     * not be interrupted, and the next tick will do. */
    if (preempt_off == 0 && resched && (read_rflags() & RFLAGS_IF)) {
        sched_yield();
    }
}

/* -- sleeping and periods --------------------------------------------------- */

static void sleep_until(uint64_t tick)
{
    if (preempt_off != 0) {
        sched_fatal("sleeping with preemption disabled", current->name);
    }

    const section_t s = section_enter();
    if (tick > timer_ticks()) {
        current->state     = TASK_SLEEPING;
        current->wake_tick = tick;
        queue_push(&wheel[tick % WHEEL_SLOTS], current);
        section_measure(&s);
        /* Straight into the scheduler with interrupts still closed. The int
         * works regardless, and whoever runs next has its own RFLAGS. */
        sched_yield();
    }
    irq_restore(s.flags);
}

void sched_sleep(uint64_t ticks)
{
    sleep_until(timer_ticks() + ticks);
}

void sched_set_period(uint64_t ticks)
{
    current->period   = ticks;
    current->deadline = timer_ticks() + ticks;
}

uint64_t sched_wait_period(void)
{
    const uint64_t now    = timer_ticks();
    uint64_t       missed = 0;

    if (current->period == 0) {
        sched_fatal("sched_wait_period() without a period", current->name);
    }
    if (now >= current->deadline) {
        missed = (now - current->deadline) / current->period + 1;
        current->deadline += missed * current->period;
    }

    const uint64_t release = current->deadline;
    current->deadline += current->period;
    sleep_until(release);
    return missed;
}

/* -- tasks ------------------------------------------------------------------ */

void sched_exit(void)
{
    /* It cannot free the stack it is standing on, so idle does that. Idle only
     * runs after the switch below, when nothing uses the stack any more. */
    if (preempt_off != 0) {
        sched_fatal("ending with preemption disabled", current->name);
    }
    (void)irq_save();
    current->state = TASK_DEAD;
    queue_push(&dead, current);
    sched_yield();
    __builtin_unreachable();
}

/* The first function of every task. Reached by iretq, not by a call. */
static void task_start(task_entry_t entry, void *arg)
{
    entry(arg);
    sched_exit();
}

int sched_create(const char *name, task_entry_t entry, void *arg, uint32_t priority)
{
    if (priority >= SCHED_PRIORITIES) {
        sched_fatal("no such priority", name);
    }

    task_t  *t     = kzalloc(sizeof(task_t));
    uint8_t *stack = kmalloc(STACK_SIZE);
    if (t == NULL || stack == NULL) {
        kfree(t);
        kfree(stack);
        return -1;
    }

    /* System V expects RSP to be 8 below a multiple of 16 on entry to a
     * function, where a call would have left it after pushing the return
     * address. That slot stays zero: task_start never returns. */
    const uint64_t     top = (uint64_t)(uintptr_t)(stack + STACK_SIZE) & ~15ULL;
    interrupt_frame_t *f   = (interrupt_frame_t *)(uintptr_t)(top - 16) - 1;

    memset(f, 0, sizeof(*f) + 16);
    f->rip    = (uint64_t)(uintptr_t)task_start;
    f->rdi    = (uint64_t)(uintptr_t)entry;
    f->rsi    = (uint64_t)(uintptr_t)arg;
    f->cs     = GDT_SEL_KERNEL_CODE;
    f->ss     = GDT_SEL_KERNEL_DATA;
    f->rflags = RFLAGS_IF | 2; /* bit 1 is always set */
    f->rsp    = top - 8;

    t->frame    = f;
    t->priority = priority;
    t->stack    = stack;
    t->name     = name;

    const section_t s = section_enter();
    make_ready(t);
    task_count++;
    section_leave(&s);

    if (priority > current->priority) {
        sched_yield();
    }
    return 0;
}

/* Runs when nothing else wants to. Frees the tasks that ended, then stops the
 * CPU until the next interrupt. */
static void idle(void *arg)
{
    (void)arg;
    for (;;) {
        const section_t s = section_enter();
        task_t         *t = queue_pop(&dead);
        section_leave(&s);

        if (t != NULL) {
            kfree(t->stack);
            kfree(t);
            const section_t c = section_enter();
            task_count--;
            section_leave(&c);
        } else {
            __asm__ __volatile__("hlt");
        }
    }
}

void sched_init(void)
{
    idt_register_handler(SCHED_VECTOR_YIELD, yield_handler);

    /* The code running now becomes a task by being given a name and a
     * priority. Its frame is filled in the first time it is interrupted. */
    main_task.name     = "main";
    main_task.priority = SCHED_PRIO_MAIN;
    main_task.state    = TASK_RUNNING;

    /* One store, after everything it makes visible to the tick handler. */
    __asm__ __volatile__("" : : : "memory");
    current    = &main_task;
    task_count = 1;

    if (sched_create("idle", idle, NULL, 0) != 0) {
        sched_fatal("no memory for the idle task", "idle");
    }
    serial_printf("[sched] %u priorities, %u byte stacks, yield on vector %x\n",
                  (uint64_t)SCHED_PRIORITIES, (uint64_t)STACK_SIZE,
                  (uint64_t)SCHED_VECTOR_YIELD);
}

uint64_t sched_ticks_used(void)
{
    return current->ticks_used;
}

uint32_t sched_task_count(void)
{
    return task_count;
}

uint64_t sched_longest_section(void)
{
    return longest_section;
}

const char *sched_current_name(void)
{
    return (current != NULL) ? current->name : "none";
}
