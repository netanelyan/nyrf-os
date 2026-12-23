/* The scheduler (feature 4 of the research document): preemptive, priority
 * based, and bounded in time.
 *
 * Tasks are kernel threads - ring 0, one shared address space, each with its
 * own stack. The policy is the one the research settled on:
 *
 *   - 32 priority levels, higher number = more urgent. A ready task always
 *     runs before any ready task of lower priority, preempting it at once.
 *   - Within one level, round robin with a time slice of SCHED_SLICE_TICKS.
 *   - Choosing the next task is find-highest-set-bit on a 32-bit mask of
 *     non-empty levels, then the head of that level's queue: the same few
 *     instructions whether there are two tasks or two hundred. "Fast on
 *     average" is not the goal; "bounded" is.
 *   - Level 0 is the idle task's alone, and it runs only when nothing else
 *     is ready.
 *
 * Switching happens in exactly one place: on the way out of an interrupt,
 * when irq_dispatch() calls sched_maybe_switch(). A task that wants to give
 * up the CPU - to sleep, to wait, to yield - raises a software interrupt
 * (int $0x81) to get there, so voluntary and forced switches are the same
 * mechanism and a not-running task is always parked inside an interrupt
 * frame. See isr.asm.
 *
 * Locking is "interrupts off". On one core that is complete: the scheduler's
 * state is touched only by interrupt handlers (which run with interrupts off)
 * and by task code inside irq_save()/irq_restore(), and the critical sections
 * are a few list operations long.
 */
#ifndef NYRF_SCHED_H
#define NYRF_SCHED_H

#include <kernel/idt.h>

#include <stdint.h>

#define SCHED_PRIORITIES  32
#define SCHED_MAX_TASKS   16
#define SCHED_STACK_SIZE  (16 * 1024)
#define SCHED_SLICE_TICKS 10      /* 10 ms of a 1 kHz tick */

/* The levels the kernel's own tasks use. Anything in 1-31 is valid. */
#define PRIO_IDLE    0
#define PRIO_LOW     4            /* background load: `spin` */
#define PRIO_SHELL   16
#define PRIO_RT      28           /* the periodic task `rt` measures with */

#define TASK_FREE     0
#define TASK_READY    1
#define TASK_RUNNING  2
#define TASK_SLEEPING 3           /* on the sleep queue, waiting for a tick */
#define TASK_BLOCKED  4           /* on a wait queue, maybe with a timeout */
#define TASK_DEAD     5           /* exited; its slot is reclaimed on switch-out */
#define TASK_NEW      6           /* slot claimed, stack being prepared */

struct task;

/* Tasks waiting for something - for now, the shell waiting for input. An
 * interrupt handler that produces the thing calls sched_wake_all(). */
typedef struct {
    struct task *head;
    struct task *tail;
} waitq_t;

/* Turns the code that is running now - kernel_main on the boot stack - into
 * the idle task, and claims the yield vector. */
void sched_init(void);

/* Lets the first switch happen. Interrupts are enabled on return, and the
 * caller is the idle task from then on. */
void sched_start(void);

/* Creates a task that runs entry(arg) at `prio` and exits when it returns.
 * Returns its ID, or -1 if every slot is taken. Callable before
 * sched_start() and from any task. */
int sched_spawn(const char *name, uint8_t prio, void (*entry)(void *), void *arg);

/* Gives up the rest of the time slice; the task stays ready. */
void sched_yield(void);

/* Sleeps until the tick count reaches `tick`, or for `ticks` ticks. A tick
 * in the past returns at once.
 *
 * sched_sleep_ticks(n) wakes on the n-th tick from now - between n - 1 and n
 * periods away, because the current period has partly elapsed. Periodic
 * work wants exactly that (wake on the boundary); "wait at least n periods"
 * is sched_sleep_ticks(n + 1). */
void sched_sleep_until(uint64_t tick);
void sched_sleep_ticks(uint64_t ticks);

/* Blocks the current task on q until sched_wake_all(q) or until
 * `timeout_ticks` pass (0 = no timeout). Returns 1 if woken, 0 on timeout.
 *
 * Must be called with interrupts disabled, and returns with them still
 * disabled. That is not an inconvenience but the whole contract: the caller
 * checks its condition ("is the queue empty?") and blocks in one atomic step,
 * so an interrupt that makes the condition true cannot slip in between the
 * check and the block and be lost. */
int sched_wait(waitq_t *q, uint64_t timeout_ticks);

/* Makes every task on q ready. Safe from interrupt handlers. */
void sched_wake_all(waitq_t *q);

/* Ends the calling task. */
__attribute__((noreturn)) void sched_exit(void);

/* Ends another task. Refuses the idle task and the caller itself. Returns 0
 * on success, -1 if there is no such task or it may not be killed. */
int sched_kill(uint32_t id);

/* Called by the tick handler: CPU accounting, waking sleepers whose time has
 * come, and time slices. */
void sched_tick(uint64_t now);

/* Called by irq_dispatch() on every interrupt. Returns the frame to resume. */
interrupt_frame_t *sched_maybe_switch(interrupt_frame_t *frame);

/* -- introspection, for `ps` and the status bar --------------------------- */

typedef struct {
    uint32_t id;
    uint8_t  prio;
    uint8_t  state;
    char     name[16];
    uint64_t ticks_run;     /* ticks during which this task was the one running */
    uint64_t switches_in;   /* times it was switched to */
    uint64_t spawn_tick;
    uint32_t stack_used;    /* high-water mark, bytes; 0 for idle */
} task_info_t;

/* Copies out every live task, in slot order. Returns how many. */
int sched_snapshot(task_info_t *out, int max);

const char *sched_current_name(void);
int         sched_running(void);   /* sched_start() has run */
uint32_t    sched_current_id(void);
int         sched_task_alive(uint32_t id);
uint64_t    sched_switch_count(void);
uint64_t    sched_idle_ticks(void);
const char *sched_state_name(uint8_t state);

#endif /* NYRF_SCHED_H */
