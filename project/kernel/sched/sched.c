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
 * Floating point: see the FPU section below. The kernel is compiled without
 * it, but programs have it, and so do the few kernel tasks that run the
 * JavaScript engine.
 */

#include <kernel/catch.h>
#include <kernel/idt.h>
#include <kernel/lapic.h>
#include <kernel/smp.h>
#include <kernel/sched.h>
#include <kernel/tss.h>
#include <kernel/vmm.h>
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
#define STACK_SIZE (16 * 4096 - 16) /* a TLS handshake under a pipe under a shell: room for all of it */

/* The states, as sched.h numbers them for task_info_t. */
typedef enum {
    TASK_READY    = SCHED_STATE_READY,
    TASK_RUNNING  = SCHED_STATE_RUNNING,
    TASK_SLEEPING = SCHED_STATE_SLEEPING,
    TASK_BLOCKED  = SCHED_STATE_BLOCKED, /* on a wait queue, maybe with a timeout */
    TASK_DEAD     = SCHED_STATE_DEAD,
    TASK_AWAY     = SCHED_STATE_AWAY,    /* its program on a worker, or waiting for one */
} task_state_t;

/* What every stack is filled with when it is made, so that how deep it ever
 * got can be read back: ps shows each task's high-water mark. */
#define STACK_FILL 0x5A5A5A5A5A5A5A5AULL

typedef struct task {
    interrupt_frame_t *frame;      /* where it stopped; stale while running  */
    struct task       *next;       /* in whichever one queue it is in        */
    task_state_t       state;
    uint32_t           priority;
    uint64_t           wake_tick;  /* while sleeping, or blocked with a timeout */
    uint64_t           period;     /* 0: not periodic                        */
    uint64_t           deadline;   /* the tick its current period ends at    */
    int                edf;        /* in the EDF band: queued by deadline    */
    uint64_t           space;      /* its address space; 0: the kernel's     */
    uint64_t           stack_top;  /* where ring 3's interrupts land         */
    volatile int      *stop;       /* its program asked to end (Ctrl+C)      */
    int                cpu;        /* the worker it is on; 0: none            */
    uint64_t           away_cycles; /* TSC cycles its program ran on workers  */
    uint64_t           ticks_used;
    void              *stack;      /* NULL for main, which runs on the boot stack */
    const char        *name;
    void              *fpu;        /* a program's x87 and SSE registers, FXSAVE's 512 bytes; NULL for the kernel's own */
    int                fpu_cpu;    /* the CPU whose registers hold them now, or -1 */
    uint8_t            kfpu;       /* a kernel task with registers of its own: loaded whenever it runs */
    uint32_t           stack_size;

    /* Blocking. A task waiting with a timeout is on its wait queue through
     * wnext and in the wheel through next at the same time; whichever comes
     * first, a wake-up or the timeout, takes it out of the other. */
    struct task *wnext;
    waitq_t     *waitq;            /* the queue it is blocked on, or NULL     */
    int          timed;            /* also in the wheel, until wake_tick      */
    int          woken;            /* sched_wait()'s answer: woken, not timed out */

    /* Task-local slots (sched.h): which terminal, shell and input queue
     * this task's code means when it says "the terminal". */
    void *tls[SCHED_TLS_SLOTS];

    /* Where a CPU fault sends it back to (catch.h), or NULL. Not a slot:
     * the tasks it starts must not inherit it. */
    fault_catch_t *catch_point;

    /* For ps, top and kill. */
    struct task *all_next;         /* every task, in creation order          */
    uint32_t     id;
    uint64_t     switches_in;
    uint64_t     created_tick;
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

/* The running task's slots. Before sched_init() there is no task, and
 * these are the boot code's. */
static void *boot_tls[SCHED_TLS_SLOTS];
void       **sched_tls = boot_tls;
static task_t *idle_task;

static volatile int      resched;      /* a switch is wanted               */
static volatile uint32_t preempt_off;  /* nesting depth of preempt_disable */

static volatile uint32_t task_count;   /* created and not yet freed        */
static volatile int      edf_tasks;    /* in the EDF band: idle polls, not halts */
static int               tasks_away;   /* programs on the workers (smp.h): idle polls for them */
static volatile int      bsp_polling;  /* idle is looking at the home queue: no IPI needed */
static void              drain_home(void);
static int               home_pending(void);

static task_t  *all_head, *all_tail;   /* every task not yet freed         */
static uint32_t next_id = 1;           /* main is 0                        */
static uint64_t switch_count;          /* switches to a different task     */
static uint64_t wheel_done;            /* the last tick the wheel was swept for */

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

/* Takes t out of the middle of a queue: for kill, and for a wait that ends
 * before its timeout. A walk, but queues are short and this is never on the
 * tick's path. */
static void queue_remove(queue_t *q, task_t *t)
{
    task_t *prev = NULL;
    for (task_t *c = q->head; c != NULL; prev = c, c = c->next) {
        if (c == t) {
            if (prev == NULL) {
                q->head = t->next;
            } else {
                prev->next = t->next;
            }
            if (q->tail == t) {
                q->tail = prev;
            }
            return;
        }
    }
}

static void wq_push(waitq_t *q, task_t *t)
{
    t->wnext = NULL;
    if (q->head == NULL) {
        q->head = t;
    } else {
        q->tail->wnext = t;
    }
    q->tail = t;
}

static void wq_remove(waitq_t *q, task_t *t)
{
    task_t *prev = NULL;
    for (task_t *c = q->head; c != NULL; prev = c, c = c->wnext) {
        if (c == t) {
            if (prev == NULL) {
                q->head = t->wnext;
            } else {
                prev->wnext = t->wnext;
            }
            if (q->tail == t) {
                q->tail = prev;
            }
            return;
        }
    }
}

static void make_ready(task_t *t)
{
    t->state = TASK_READY;
    if (t->edf) {
        /* Into its band by deadline, earliest first; after any with the same
         * one, so that equals still take turns. */
        queue_t *q    = &ready[t->priority];
        task_t **link = &q->head;
        task_t  *prev = NULL;
        while (*link != NULL && (!(*link)->edf || (*link)->deadline <= t->deadline)) {
            prev = *link;
            link = &(*link)->next;
        }
        t->next = *link;
        *link   = t;
        if (t->next == NULL) {
            q->tail = t;
        }
        (void)prev;
    } else {
        queue_push(&ready[t->priority], t);
    }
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

/* A task the wheel found due: a sleeper, or a wait that timed out - which
 * also leaves its wait queue, and learns it was not woken. */
static void wheel_wake(task_t *t)
{
    if (t->state == TASK_BLOCKED) {
        wq_remove(t->waitq, t);
        t->waitq = NULL;
        t->woken = 0;
    }
    t->timed = 0;
    make_ready(t);
}

static void sweep_slot(uint64_t tick, uint64_t now)
{
    queue_t *slot = &wheel[tick % WHEEL_SLOTS];
    queue_t  due  = *slot;
    task_t  *t;

    slot->head = NULL;
    while ((t = queue_pop(&due)) != NULL) {
        if (t->wake_tick <= now) {
            wheel_wake(t);
        } else {
            queue_push(slot, t);
        }
    }
}

void sched_tick(void)
{
    if (current == NULL) {
        return;
    }

    /* Usually one tick has passed. When the timer has caught up on lost
     * ticks (timer.h), several have: the task that was running is charged
     * for all of them, so CPU shares still add up to the time that went by,
     * and every slot passed over is swept - a sleeper due in one of them
     * would otherwise wait another lap of the wheel. A gap of a whole lap
     * or more sweeps every slot once. */
    const uint64_t now     = timer_ticks();
    const uint64_t elapsed = now > wheel_done ? now - wheel_done : 1;
    current->ticks_used += elapsed;

    const uint64_t sweeps = elapsed < WHEEL_SLOTS ? elapsed : WHEEL_SLOTS;
    for (uint64_t i = sweeps; i > 0; i--) {
        sweep_slot(now - i + 1, now);
    }
    wheel_done = now;

    /* Programs back from the workers whose IPI was not sent, because idle
     * was looking then, and then stopped: they wait a tick at most. */
    drain_home();

    /* Always, even if nothing woke up: it is how tasks of equal priority take
     * turns. When there is nobody else, the same task is picked again. */
    resched = 1;
}

/* -- the FPU -----------------------------------------------------------------------------------
 *
 * The kernel never uses the x87 or SSE registers (-mgeneral-regs-only), so
 * a CPU's hold the state of the last program that ran on it, for as long as
 * no other program does. A program's are saved when it leaves a CPU, and
 * loaded when it comes to one unless that CPU's still hold its latest:
 * a system call's trip to CPU 0 and back costs one FXSAVE.
 *
 * Kernel tasks with registers. The JavaScript engine (kernel/js/) and the
 * DOM (kernel/web/dom.c) are the one part of the kernel compiled with SSE,
 * since a script's numbers are doubles; the task that runs a page's scripts
 * calls sched_fpu_kernel() before it touches them, and from then on is
 * treated as a program would be, except that its registers are loaded
 * whenever it is switched to, not only on the way to ring 3 (kfpu). Why
 * that is safe, path by path:
 *
 *   - fpu_holder[cpu] is whose state the registers hold. Every switch on
 *     CPU 0 starts with fpu_leave(prev): if prev is the holder, its
 *     registers are saved. So whenever a task without registers runs, the
 *     registers are the holder's, saved; nothing it does can change them,
 *     because nothing it runs is compiled with SSE.
 *   - The tick, or any interrupt, arriving while a kfpu task is in the
 *     middle of SSE code: the interrupt path - isr.asm, the handlers, the
 *     scheduler - is general-regs-only, so the vector registers are still
 *     the task's when sched_switch() saves them in fpu_leave().
 *   - A program in a system call on CPU 0 while workers run: its state is
 *     not loaded (the condition below), and its kernel side uses none. If
 *     a kfpu task ran in between, the holder is that task, so the program's
 *     return to ring 3 - here (sched_to_user) or on a worker - finds the
 *     holder is not itself and loads its own.
 *   - Workers run only programs; kernel tasks, kfpu ones included, run on
 *     CPU 0 alone, so fpu_holder[0] is the only entry they ever take.
 *   - Interrupt handlers never call into the engine: its entry points live
 *     on the script task, and kernel/web/script.c checks sched_fpu_mine()
 *     before each, halting if a task without registers ever gets there.
 *
 * The cost when no script runs is the kfpu test below; when one does, a
 * switch to or from its task is an FXSAVE and an FXRSTOR, 512 bytes each. */

static task_t *fpu_holder[SMP_MAX_CPUS];

static void fpu_leave(task_t *t, int cpu)
{
    if (t->fpu != NULL && fpu_holder[cpu] == t && t->fpu_cpu == cpu) {
        __asm__ __volatile__("fxsave64 (%0)" : : "r"(t->fpu) : "memory");
    }
}

static void fpu_enter(task_t *t, int cpu)
{
    if (t->fpu != NULL && (fpu_holder[cpu] != t || t->fpu_cpu != cpu)) {
        __asm__ __volatile__("fxrstor64 (%0)" : : "r"(t->fpu) : "memory");
        fpu_holder[cpu] = t;
        t->fpu_cpu      = cpu;
    }
}

int sched_fpu_kernel(void)
{
    if (current->fpu == NULL && !sched_fpu_init()) {
        return 0;
    }
    /* The registers are this task's from now on: loaded at once (whoever
     * held them was saved when it last left), and at every switch back. */
    const uint64_t flags = irq_save();
    current->kfpu = 1;
    fpu_enter(current, 0);
    irq_restore(flags);
    return 1;
}

int sched_fpu_mine(void)
{
    return current != NULL && current->kfpu && current->fpu != NULL && fpu_holder[0] == current;
}

int sched_fpu_init(void)
{
    uint8_t *f = kzalloc(512);
    if (f == NULL) {
        return 0;
    }
    /* As after FNINIT, and SSE's defaults: round to nearest, every exception masked. */
    *(uint16_t *)(f + 0)  = 0x037F; /* FCW */
    *(uint32_t *)(f + 24) = 0x1F80; /* MXCSR */
    const uint64_t flags = irq_save();
    current->fpu     = f;
    current->fpu_cpu = -1;
    irq_restore(flags);
    return 1;
}

void sched_fpu_boot(void)
{
    write_cr0((read_cr0() & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE);
    write_cr4(read_cr4() | CR4_OSFXSR | CR4_OSXMMEXCPT);
    __asm__ __volatile__("fninit");
}

interrupt_frame_t *sched_switch(interrupt_frame_t *frame)
{
    if (!resched || preempt_off != 0) {
        return frame;
    }
    resched = 0;

    task_t *prev   = current;
    current->frame = frame;
    if (current->state == TASK_RUNNING) {
        make_ready(current);
    }
    current        = pick_next();
    current->state = TASK_RUNNING;
    sched_tls      = current->tls;
    if (current->space != prev->space) {
        vmm_space_activate(current->space);
    }
    if (current->stack_top != 0) {
        tss_set_rsp0(current->stack_top);
    }

    if (current != prev) {
        /* A program's registers, when it is to run here as a program: with
         * workers, one on CPU 0 is in the kernel, and goes back to ring 3 on
         * a worker (sched_to_user). */
        fpu_leave(prev, 0);
        if (sched_workers == 0 || (current->frame->cs & 3) == 3 || current->kfpu) {
            fpu_enter(current, 0);
        }
        if (prev == idle_task) {
            bsp_polling = 0;
        }
        current->switches_in++;
        switch_count++;

        /* The interrupts-off measurement (cpu.h). A task that gave up the
         * CPU from inside an interrupts-off section - sleeping or waiting,
         * through int with interrupts closed - ends that section here; the
         * time it then spends asleep is not interrupts-off time. A task
         * resumed inside one starts its section again now. Only an int can
         * leave a frame with interrupts closed: hardware interrupts are
         * taken only when they are open. */
        const uint64_t t = rdtsc();
        if (!(frame->rflags & RFLAGS_IF) && t - cpu_irqoff_start > cpu_irqoff_max) {
            cpu_irqoff_max = t - cpu_irqoff_start;
        }
        if (!(current->frame->rflags & RFLAGS_IF)) {
            cpu_irqoff_start = t;
        }
    }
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

/* -- waiting for an event ---------------------------------------------------- */

int sched_wait(waitq_t *q, uint64_t timeout_ticks)
{
    if (preempt_off != 0) {
        sched_fatal("waiting with preemption disabled", current->name);
    }

    /* Normally called with interrupts already closed, by a caller that has
     * just found its condition false (sched.h): saving again leaves them so,
     * and the int below enters the scheduler regardless. */
    const uint64_t flags = irq_save();
    current->state = TASK_BLOCKED;
    current->waitq = q;
    current->woken = 0;
    wq_push(q, current);
    current->timed = timeout_ticks != 0;
    if (current->timed) {
        current->wake_tick = timer_ticks() + timeout_ticks;
        queue_push(&wheel[current->wake_tick % WHEEL_SLOTS], current);
    }
    sched_yield();
    const int woken = current->woken;
    irq_restore(flags);
    return woken;
}

void sched_wake_all(waitq_t *q)
{
    const uint64_t flags   = irq_save();
    int            preempt = 0;
    task_t        *t;

    while ((t = q->head) != NULL) {
        q->head = t->wnext;
        if (t->timed) {
            queue_remove(&wheel[t->wake_tick % WHEEL_SLOTS], t);
            t->timed = 0;
        }
        t->waitq = NULL;
        t->woken = 1;
        make_ready(t);
        if (current != NULL && t->priority > current->priority) {
            preempt = 1;
        }
    }
    q->tail = NULL;
    if (preempt) {
        resched = 1;
    }
    irq_restore(flags);

    /* A task of higher priority than the caller runs at once. From an
     * interrupt handler that happens on the way out of the interrupt, which
     * resched just asked for; from a task with interrupts open, by yielding
     * now. */
    if (preempt && (flags & RFLAGS_IF) && preempt_off == 0) {
        sched_yield();
    }
}

/* -- sleeping and periods --------------------------------------------------- */

void sched_sleep_until(uint64_t tick)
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
    sched_sleep_until(timer_ticks() + ticks);
}

void sched_set_period(uint64_t ticks)
{
    current->period   = ticks;
    current->deadline = timer_ticks() + ticks;
}

void sched_set_space(uint64_t space)
{
    const uint64_t flags = irq_save();
    current->space       = space;
    vmm_space_activate(space);
    irq_restore(flags);
}

void sched_set_edf(uint64_t ticks)
{
    const uint64_t flags = irq_save();
    sched_set_period(ticks);
    current->priority = SCHED_PRIO_EDF; /* running: in no queue, so it can change band now */
    if (!current->edf) {
        edf_tasks++;
    }
    current->edf = 1;
    irq_restore(flags);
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
    sched_sleep_until(release);
    return missed;
}

/* -- tasks ------------------------------------------------------------------ */

void sched_exit(void)
{
    if (current->edf) {
        current->edf = 0;
        edf_tasks--;
    }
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
    return sched_create_sized(name, entry, arg, priority, STACK_SIZE);
}

int sched_create_sized(const char *name, task_entry_t entry, void *arg, uint32_t priority, uint32_t stack_size)
{
    if (priority >= SCHED_PRIORITIES) {
        sched_fatal("no such priority", name);
    }
    /* 16 bytes short of whole pages, as STACK_SIZE is, for the heap's header. */
    const uint32_t size = stack_size <= STACK_SIZE + 16 ? STACK_SIZE : stack_size - 16;

    task_t  *t     = kzalloc(sizeof(task_t));
    uint8_t *stack = kmalloc(size);
    if (t == NULL || stack == NULL) {
        kfree(t);
        kfree(stack);
        return -1;
    }

    /* Every word marked, so that sched_snapshot() can tell how deep the
     * stack has ever been used: the first word from the bottom that still
     * holds the mark is the high-water line. */
    memset(stack, (int)(STACK_FILL & 0xFF), size);

    /* System V expects RSP to be 8 below a multiple of 16 on entry to a
     * function, where a call would have left it after pushing the return
     * address. That slot stays zero: task_start never returns. */
    const uint64_t     top = (uint64_t)(uintptr_t)(stack + size) & ~15ULL;
    t->stack_top             = top;
    interrupt_frame_t *f   = (interrupt_frame_t *)(uintptr_t)(top - 16) - 1;

    memset(f, 0, sizeof(*f) + 16);
    f->rip    = (uint64_t)(uintptr_t)task_start;
    f->rdi    = (uint64_t)(uintptr_t)entry;
    f->rsi    = (uint64_t)(uintptr_t)arg;
    f->cs     = GDT_SEL_KERNEL_CODE;
    f->ss     = GDT_SEL_KERNEL_DATA;
    f->rflags = RFLAGS_IF | 2; /* bit 1 is always set */
    f->rsp    = top - 8;

    /* A new task starts with its creator's slots: what a command starts
     * still writes to the terminal the command was typed in. */
    for (int i = 0; i < SCHED_TLS_SLOTS; i++) {
        t->tls[i] = sched_tls[i];
    }
    t->frame        = f;
    t->priority     = priority;
    t->stack        = stack;
    t->stack_size   = size;
    t->name         = name;
    t->created_tick = timer_ticks();

    const section_t s = section_enter();
    t->id = next_id++;
    if (all_head == NULL) {
        all_head = t;
    } else {
        all_tail->all_next = t;
    }
    all_tail = t;
    make_ready(t);
    task_count++;
    section_leave(&s);

    const int id = (int)t->id; /* read before the yield: t may be gone after it */
    if (priority > current->priority) {
        sched_yield();
    }
    return id;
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
            /* Off the list of all tasks first, under cli: ps walks it. */
            const section_t c = section_enter();
            task_t         *prev = NULL;
            for (task_t *a = all_head; a != NULL; prev = a, a = a->all_next) {
                if (a == t) {
                    if (prev == NULL) {
                        all_head = t->all_next;
                    } else {
                        prev->all_next = t->all_next;
                    }
                    if (all_tail == t) {
                        all_tail = prev;
                    }
                    break;
                }
            }
            task_count--;
            section_leave(&c);

            /* main has no stack of its own and is not on the heap: it is
             * only taken off the lists. */
            if (t != &main_task) {
                for (int i = 0; i < SMP_MAX_CPUS; i++) {
                    if (fpu_holder[i] == t) {
                        fpu_holder[i] = NULL;
                    }
                }
                kfree(t->fpu);
                kfree(t->stack);
                kfree(t);
            }
        } else if (tasks_away > 0) {
            /* Programs are on the workers, and their system calls come back
             * here: waking from hlt for each one would cost more than the
             * call. Idle looks at the queue they come back on instead, and
             * the workers need not send an IPI while it does. */
            bsp_polling = 1;
            __asm__ __volatile__("mfence" ::: "memory");
            if (home_pending()) {
                __asm__ __volatile__("int %0" : : "i"(SCHED_VECTOR_POLL) : "memory");
            } else {
                __asm__ __volatile__("pause");
            }
        } else if (edf_tasks > 0) {
            /* A deadline task is about - a game: waking from hlt costs, on a
             * virtual machine most of all (the host's own scheduler is in the
             * way), so idle waits awake until the next tick. */
            __asm__ __volatile__("pause");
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
    main_task.name         = "main";
    main_task.priority     = SCHED_PRIO_MAIN;
    main_task.state        = TASK_RUNNING;
    main_task.id           = 0;
    main_task.created_tick = timer_ticks();
    all_head = all_tail = &main_task;
    wheel_done          = timer_ticks();

    /* One store, after everything it makes visible to the tick handler. */
    for (int i = 0; i < SCHED_TLS_SLOTS; i++) {
        main_task.tls[i] = boot_tls[i];
    }
    __asm__ __volatile__("" : : : "memory");
    current    = &main_task;
    sched_tls  = main_task.tls;
    task_count = 1;

    if (sched_create("idle", idle, NULL, 0) < 0) {
        sched_fatal("no memory for the idle task", "idle");
    }
    idle_task = all_tail;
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

/* -- coming back from a fault (catch.h) ------------------------------------------- */

void fault_catch_arm(fault_catch_t *c)
{
    if (current != NULL) {
        current->catch_point = c;
    }
}

fault_catch_t *fault_catch_take(const interrupt_frame_t *frame)
{
    /* Interrupts on and preemption on: no section of the kernel's - a
     * list the heap was relinking, a lock taken with cli - is left
     * halfway. preempt_off is global, but only the task that raised it
     * can be running while it is up. */
    if (current == NULL || current->catch_point == NULL || (frame->cs & 3) != 0 ||
        !(frame->rflags & RFLAGS_IF) || preempt_off != 0) {
        return NULL;
    }
    fault_catch_t *c     = current->catch_point;
    current->catch_point = NULL; /* once: a fault on the way back is the machine's */
    return c;
}

/* -- the other CPUs (smp.h) ------------------------------------------------------- */

/* A program's task is AWAY while its ring 3 code is on a worker, or waiting
 * for one: in no queue of CPU 0's, its frame the ring 3 one it goes back to.
 * Tasks change hands through two queues under one spinlock - the only state
 * CPU 0 and the workers share - and only once the CPU giving a task up has
 * left its stack: isr_common calls sched_after_switch() when it is on the
 * next one. Any sooner, and two CPUs could be on the same stack.
 *
 * On a worker a task only ever runs ring 3 code. Its system calls and faults
 * go back to CPU 0, which runs them as kernel code always ran: one CPU,
 * interrupts-off sections that exclude everything. A few calls that read
 * only what is the program's own, a worker answers itself. */

typedef struct {
    int                up;
    volatile int       polling; /* idle and looking: no IPI needed            */
    uint64_t           poll_until; /* TSC: look rather than halt until then   */
    task_t            *task;    /* running here; NULL: idle                   */
    interrupt_frame_t *idle;    /* where the idle loop stopped                */
    task_t            *handoff; /* given up, passed on once off its stack     */
    int                to_home; /* ...to CPU 0, rather than to another worker */
    uint64_t           since;   /* TSC: when task started here                */
    uint64_t           busy;    /* TSC cycles spent running programs          */
} cpu_t;

static cpu_t        cpu_of[SMP_MAX_CPUS];
static queue_t      away_q, home_q; /* waiting for a worker; back for CPU 0 */
static uint64_t     poll_cycles;    /* how long a worker looks before it halts */

static int home_pending(void)
{
    return home_q.head != NULL;
}
static volatile int smp_lock_word;
volatile int        sched_workers;
static uint64_t     slice_cycles;   /* a worker's time slice: 10 ms */
static int          deadline_timer;
int (*sched_worker_syscall)(void **tls, interrupt_frame_t *frame);

/* Always taken with interrupts closed, by CPU 0 and the workers alike. */
static void smp_lock(void)
{
    while (__atomic_exchange_n(&smp_lock_word, 1, __ATOMIC_ACQUIRE)) {
        while (smp_lock_word) {
            cpu_pause();
        }
    }
}

static void smp_unlock(void)
{
    __atomic_store_n(&smp_lock_word, 0, __ATOMIC_RELEASE);
}

static task_t *take_away(void)
{
    if (away_q.head == NULL) {
        return NULL; /* a look without the lock; the pop below is under it */
    }
    smp_lock();
    task_t *t = queue_pop(&away_q);
    smp_unlock();
    return t;
}

static void wake_a_worker(void)
{
    /* A worker that is looking will see it: the fence orders the push
     * before reading the flag, as the worker's orders clearing the flag
     * before its last look - one of the two sees the other. */
    __asm__ __volatile__("mfence" ::: "memory");
    for (int c = 1; c < SMP_MAX_CPUS; c++) {
        if (cpu_of[c].up && cpu_of[c].task == NULL && cpu_of[c].polling) {
            return;
        }
    }
    for (int c = 1; c < SMP_MAX_CPUS; c++) {
        if (cpu_of[c].up && cpu_of[c].task == NULL) {
            smp_send_ipi(c, SMP_VECTOR_WAKE);
            return;
        }
    }
    /* All busy: the next worker tick takes turns. */
}

void sched_after_switch(void)
{
    if (sched_workers == 0) {
        return;
    }
    cpu_t  *c = &cpu_of[smp_this_cpu()];
    task_t *t = c->handoff;
    if (t == NULL) {
        return;
    }
    c->handoff = NULL;
    smp_lock();
    queue_push(c->to_home ? &home_q : &away_q, t);
    smp_unlock();
    if (c->to_home) {
        __asm__ __volatile__("mfence" ::: "memory");
        if (!bsp_polling) {
            smp_send_ipi(0, SMP_VECTOR_HOME);
        }
    } else {
        wake_a_worker();
    }
}

/* CPU 0, at a return to ring 3: the program goes to a worker, and CPU 0 to
 * whatever is next. Without workers, an ordinary switch. */
interrupt_frame_t *sched_to_user(interrupt_frame_t *frame)
{
    if (sched_workers == 0 || current->space == 0 || preempt_off != 0) {
        interrupt_frame_t *f = sched_switch(frame);
        if ((f->cs & 3) == 3) {
            fpu_enter(current, 0); /* to ring 3 here after all */
        }
        return f;
    }
    task_t *t = current;
    t->state  = TASK_AWAY;
    t->cpu    = 0;
    resched   = 1;
    tasks_away++;
    interrupt_frame_t *next = sched_switch(frame); /* saves frame as t's; t is in no queue */
    cpu_of[0].handoff       = t;
    cpu_of[0].to_home       = 0;
    return next;
}

void sched_enter_user(interrupt_frame_t *frame)
{
    __asm__ __volatile__("int %1" : : "D"(frame), "i"(SCHED_VECTOR_RETURN) : "memory");
    for (;;) {
    }
}

void sched_set_stop(volatile int *flag)
{
    current->stop = flag;
}

/* CPU 0: programs back from the workers, ready to run their kernel side. */
static void drain_home(void)
{
    if (home_q.head == NULL) {
        return;
    }
    smp_lock();
    task_t *t;
    while ((t = queue_pop(&home_q)) != NULL) {
        make_ready(t);
        tasks_away--;
    }
    smp_unlock();
    resched = 1;
}

static void home_handler(interrupt_frame_t *frame)
{
    if (frame->vector == SMP_VECTOR_HOME) {
        lapic_eoi(); /* an IPI; SCHED_VECTOR_POLL is idle's own int */
    }
    drain_home();
}

void sched_workers_prepare(void)
{
    idt_register_handler(SMP_VECTOR_HOME, home_handler);
    idt_register_handler(SCHED_VECTOR_POLL, home_handler);
}

void sched_worker_start(int cpu)
{
    const timer_info_t *ti = timer_info();
    slice_cycles           = ti->tsc_hz / 100;
    poll_cycles            = ti->tsc_hz / 5000; /* 200 us: a system call's round trip, several times */
    deadline_timer         = ti->tsc_deadline;
    if (deadline_timer) {
        lapic_timer_deadline(SMP_VECTOR_TIMER);
        wrmsr(0x6E0, rdtsc() + slice_cycles);
    } else {
        lapic_timer_start(SMP_VECTOR_TIMER, (uint32_t)(ti->lapic_hz / 100));
    }
    cpu_of[cpu].up = 1;
    __atomic_add_fetch(&sched_workers, 1, __ATOMIC_SEQ_CST);
}

static interrupt_frame_t *run_here(int cpu, cpu_t *c, task_t *t)
{
    c->task  = t;
    c->since = rdtsc();
    t->cpu   = cpu;
    tss_set_rsp0_on(cpu, t->stack_top);
    write_cr3(t->space);
    /* The kernel's half too: its pages are global, and CPU 0 may have
     * unmapped some and used the addresses again since this CPU last
     * looked. Toggling PGE drops every entry. */
    const uint64_t cr4 = read_cr4();
    if (cr4 & CR4_PGE) {
        write_cr4(cr4 & ~CR4_PGE);
        write_cr4(cr4);
    }
    fpu_enter(t, cpu);
    return t->frame;
}

static void leave_here(cpu_t *c, task_t *t, interrupt_frame_t *frame, int to_home)
{
    const uint64_t ran = rdtsc() - c->since;
    c->busy += ran;
    t->away_cycles += ran;
    fpu_leave(t, (int)(c - cpu_of));
    t->frame   = frame;
    t->cpu     = 0;
    c->task    = NULL;
    c->handoff = t;
    c->to_home = to_home;
    if (to_home) {
        c->poll_until = rdtsc() + poll_cycles; /* it is likely back soon */
    }
}

void sched_worker_idle(int cpu)
{
    cpu_t *c = &cpu_of[cpu];
    for (;;) {
        if (rdtsc() < c->poll_until) {
            c->polling = 1;
            if (away_q.head != NULL) {
                c->polling = 0;
                __asm__ __volatile__("int %0" : : "i"(SCHED_VECTOR_POLL) : "memory");
            } else {
                cpu_pause();
            }
            continue;
        }
        c->polling = 0;
        __asm__ __volatile__("mfence" ::: "memory");
        if (away_q.head != NULL) {
            __asm__ __volatile__("int %0" : : "i"(SCHED_VECTOR_POLL) : "memory");
            continue;
        }
        __asm__ __volatile__("sti; hlt" ::: "memory");
    }
}

static interrupt_frame_t *next_here(int cpu, cpu_t *c)
{
    task_t *n = take_away();
    if (n != NULL) {
        return run_here(cpu, c, n);
    }
    write_cr3(vmm_kernel_space()); /* not a space CPU 0 may free meanwhile */
    return c->idle;
}

/* A frame below the ring 3 one, on the task's own stack, that resumes it on
 * CPU 0 in idt_home_entry(uf, fault_address) as if called there. Well below:
 * the worker making it is still running on this stack, its own calls just
 * under uf, and must not write over them. Once CPU 0 resumes the task,
 * everything below uf is free again. */
static interrupt_frame_t *home_frame(interrupt_frame_t *uf, uint64_t fault_address)
{
    interrupt_frame_t *kf = (interrupt_frame_t *)(((uintptr_t)uf - 2048) & ~(uintptr_t)15) - 1;
    memset(kf, 0, sizeof(*kf));
    kf->rip    = (uint64_t)(uintptr_t)idt_home_entry;
    kf->rdi    = (uint64_t)(uintptr_t)uf;
    kf->rsi    = fault_address;
    kf->cs     = GDT_SEL_KERNEL_CODE;
    kf->ss     = GDT_SEL_KERNEL_DATA;
    kf->rflags = 2;                            /* closed, as interrupt_dispatch has them */
    kf->rsp    = (uint64_t)(uintptr_t)uf - 8;  /* where a call would have left it */
    return kf;
}

static void worker_fatal(int cpu, const interrupt_frame_t *f) __attribute__((noreturn));
static void worker_fatal(int cpu, const interrupt_frame_t *f)
{
    uint64_t cr2 = 0;
    __asm__ __volatile__("mov %%cr2, %0" : "=r"(cr2));
    serial_printf("[smp]   CPU %u: exception %u in the kernel at %x; this CPU stops\n", (uint64_t)cpu, f->vector,
                  f->rip);
    serial_printf("[smp]   cs %x rsp %x error %x cr2 %x; running %s, idle frame %p\n", f->cs, f->rsp,
                  f->error_code, cr2, cpu_of[cpu].task != NULL ? cpu_of[cpu].task->name : "nothing",
                  (void *)cpu_of[cpu].idle);
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

/* Every interrupt a worker takes: its tick, a wake-up, or its program's
 * system call or fault. */
interrupt_frame_t *sched_worker_interrupt(interrupt_frame_t *frame)
{
    const int      cpu  = smp_this_cpu();
    cpu_t         *c    = &cpu_of[cpu];
    task_t        *t    = c->task;
    const int      user = (frame->cs & 3) == 3;
    const uint64_t v    = frame->vector;

    if (v < 32 && !user) {
        worker_fatal(cpu, frame);
    }
    if (v == LAPIC_VECTOR_SPURIOUS) {
        return frame;
    }
    if (v >= 32 && v != 0x80 && v != SCHED_VECTOR_POLL) {
        if (v == SMP_VECTOR_TIMER && deadline_timer) {
            wrmsr(0x6E0, rdtsc() + slice_cycles);
        }
        lapic_eoi();
    }
    if (t == NULL || !user) {
        if (t == NULL) {
            task_t *n = take_away();
            if (n != NULL) {
                c->idle = frame;
                return run_here(cpu, c, n);
            }
        }
        return frame;
    }
    if (v == 0x80 && sched_worker_syscall != NULL && sched_worker_syscall(t->tls, frame)) {
        return frame;
    }
    if (v == 0x80 || v < 32 || (t->stop != NULL && *t->stop)) {
        uint64_t cr2 = 0;
        if (v == 14) {
            __asm__ __volatile__("mov %%cr2, %0" : "=r"(cr2));
        }
        leave_here(c, t, home_frame(frame, cr2), 1);
        return next_here(cpu, c);
    }
    if (v == SMP_VECTOR_TIMER && away_q.head != NULL) {
        task_t *n = take_away();
        if (n != NULL) {
            leave_here(c, t, frame, 0); /* to the back of the line */
            return run_here(cpu, c, n);
        }
    }
    return frame;
}

int sched_cpu_info(int cpu, uint64_t *busy_cycles, char *running, int cap)
{
    if (cpu <= 0 || cpu >= SMP_MAX_CPUS || !cpu_of[cpu].up) {
        return 0;
    }
    /* With interrupts closed here a task on a worker cannot come home and
     * end, so its name stays readable. */
    const uint64_t flags = irq_save();
    const cpu_t   *c     = &cpu_of[cpu];
    task_t        *t     = c->task;
    *busy_cycles         = c->busy + (t != NULL ? rdtsc() - c->since : 0);
    int n                = 0;
    for (; t != NULL && t->name[n] != '\0' && n + 1 < cap; n++) {
        running[n] = t->name[n];
    }
    running[n] = '\0';
    irq_restore(flags);
    return 1;
}

/* -- what the shell sees ------------------------------------------------------ */

static task_t *find_task(uint32_t id)
{
    for (task_t *t = all_head; t != NULL; t = t->all_next) {
        if (t->id == id) {
            return t;
        }
    }
    return NULL;
}

int sched_kill(uint32_t id)
{
    const uint64_t flags = irq_save();
    task_t        *t     = find_task(id);
    if (t == NULL || t == idle_task || t == &main_task || t->state == TASK_DEAD) {
        irq_restore(flags);
        return -1;
    }
    if (t->state == TASK_AWAY) {
        /* Its program is on another CPU: asked to stop, it comes back here
         * and ends at its next tick. */
        const int ok = t->stop != NULL;
        if (ok) {
            *t->stop = 1;
        }
        irq_restore(flags);
        return ok ? 0 : -1;
    }
    if (t == current) {
        irq_restore(flags);
        sched_exit();
    }

    /* Out of whatever it is in. It is not running - this is one core, and
     * the caller is - so it is in exactly the queues its state says. */
    switch (t->state) {
    case TASK_READY:
        queue_remove(&ready[t->priority], t);
        if (ready[t->priority].head == NULL) {
            ready_mask &= ~(1u << t->priority);
        }
        break;
    case TASK_SLEEPING:
        queue_remove(&wheel[t->wake_tick % WHEEL_SLOTS], t);
        break;
    case TASK_BLOCKED:
        wq_remove(t->waitq, t);
        if (t->timed) {
            queue_remove(&wheel[t->wake_tick % WHEEL_SLOTS], t);
        }
        break;
    default:
        break;
    }
    t->state = TASK_DEAD;
    t->timed = 0;
    t->waitq = NULL;
    queue_push(&dead, t); /* idle frees it, as for a task that ended itself */
    irq_restore(flags);
    return 0;
}

/* How much of a stack has ever been used: from the top down to the lowest
 * word that no longer holds the mark sched_create() filled it with. */
static uint32_t stack_used(const task_t *t)
{
    if (t->stack == NULL) {
        return 0;
    }
    const uint64_t *w = (const uint64_t *)t->stack;
    uint32_t        i = 0;
    while (i < t->stack_size / 8 && w[i] == STACK_FILL) {
        i++;
    }
    return (uint32_t)(t->stack_size - i * 8);
}

int sched_snapshot(task_info_t *out, int max)
{
    /* Preemption off rather than interrupts: no other task can run, so none
     * can end and be freed by idle while its stack is being scanned, but the
     * tick still arrives on time - the scan reads up to 16 KiB per task. */
    sched_preempt_disable();
    int n = 0;
    for (task_t *t = all_head; t != NULL && n < max; t = t->all_next) {
        if (t->state == TASK_DEAD) {
            continue;
        }
        task_info_t *o = &out[n++];
        o->id          = t->id;
        o->prio        = (uint8_t)t->priority;
        o->state       = (uint8_t)(t->state != TASK_AWAY ? t->state
                                       : t->cpu != 0     ? TASK_RUNNING
                                                         : TASK_READY);
        o->cpu         = (uint8_t)t->cpu;
        size_t k       = 0;
        for (; t->name[k] != '\0' && k + 1 < sizeof(o->name); k++) {
            o->name[k] = t->name[k];
        }
        o->name[k]       = '\0';
        o->ticks_run     = t->ticks_used + timer_ms_to_ticks(timer_cycles_to_ns(t->away_cycles) / 1000000);
        o->switches_in   = t->switches_in;
        o->spawn_tick    = t->created_tick;
        o->stack_used    = stack_used(t);
        o->has_own_stack = t->stack != NULL;
    }
    sched_preempt_enable();
    return n;
}

int sched_task_alive(uint32_t id)
{
    const uint64_t flags = irq_save();
    const task_t  *t     = find_task(id);
    const int      alive = t != NULL && t->state != TASK_DEAD;
    irq_restore(flags);
    return alive;
}

int sched_running(void)
{
    return current != NULL;
}

uint32_t sched_current_id(void)
{
    return current != NULL ? current->id : 0;
}

uint64_t sched_switch_count(void)
{
    return switch_count;
}

uint64_t sched_idle_ticks(void)
{
    return idle_task != NULL ? idle_task->ticks_used : 0;
}

const char *sched_state_name(uint8_t state)
{
    switch (state) {
    case SCHED_STATE_READY:    return "ready";
    case SCHED_STATE_RUNNING:  return "running";
    case SCHED_STATE_SLEEPING: return "sleeping";
    case SCHED_STATE_BLOCKED:  return "blocked";
    case SCHED_STATE_DEAD:     return "dead";
    case SCHED_STATE_AWAY:     return "away";
    default:                   return "?";
    }
}
