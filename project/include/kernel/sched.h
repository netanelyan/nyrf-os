/* The scheduler - feature 4 of the research document, and the one the project
 * is named for: fixed priorities, preemptive, and a bounded cost per tick.
 *
 * The rule is short. The ready task with the highest priority runs. Tasks of
 * equal priority take turns, one tick each. A task stops running when a tick
 * finds something better to run, or when it gives the CPU up by sleeping,
 * yielding or ending.
 *
 * "Deterministic" means that the time it takes to apply that rule does not
 * depend on how many tasks there are. There is one queue per priority and one
 * bit per queue saying whether it is empty, so picking the next task is one
 * instruction to find the highest bit and one list operation.
 *
 * All tasks run in ring 0 and share the kernel's address space. Switching CR3
 * belongs here too, once feature 8 puts the game in ring 3; until there is a
 * second address space there is nothing to switch to.
 */
#ifndef NYRF_SCHED_H
#define NYRF_SCHED_H

#include <kernel/idt.h>

#include <stdint.h>

/* 32, so that "which queues have someone in them" fits one register. A larger
 * number wins. Priority 0 is taken by the idle task. */
#define SCHED_PRIORITIES 32
#define SCHED_PRIO_LOW   8
#define SCHED_PRIO_MAIN  16 /* kernel_main, once sched_init() has run */
#define SCHED_PRIO_HIGH  24

/* The shell's, and those of the tasks it starts. The shell sits where main
 * does; the serial writer just under it, so that typing always wins but the
 * serial copy still keeps up under background load; spinners at the bottom;
 * the periodic task rt above everything it measures. */
#define SCHED_PRIO_SHELL      SCHED_PRIO_MAIN
#define SCHED_PRIO_SERIAL     (SCHED_PRIO_MAIN - 1)
#define SCHED_PRIO_BACKGROUND 4
#define SCHED_PRIO_RT         28
#define SCHED_PRIO_EDF        26 /* the band served earliest deadline first: sched_set_edf() */

/* What a task is doing, as task_info_t reports it. */
#define SCHED_STATE_READY    1
#define SCHED_STATE_RUNNING  2
#define SCHED_STATE_SLEEPING 3 /* until a tick: sched_sleep(), a period */
#define SCHED_STATE_BLOCKED  4 /* on a wait queue, maybe with a timeout */
#define SCHED_STATE_DEAD     5 /* ended; idle frees it */
#define SCHED_STATE_AWAY     6 /* its program on another CPU, or waiting for one (smp.h) */

/* Tasks waiting for something an interrupt handler or another task will
 * signal. All zero is an empty queue. */
struct task;
typedef struct {
    struct task *head;
    struct task *tail;
} waitq_t;

/* Raised by int, not by hardware, to enter the scheduler voluntarily. */
#define SCHED_VECTOR_YIELD 0x81
#define SCHED_VECTOR_RETURN 0x82 /* sched_enter_user(): back to ring 3, through the scheduler */
#define SCHED_VECTOR_POLL   0x83 /* a CPU that found work by looking, not by an IPI: no EOI */

typedef void (*task_entry_t)(void *arg);

/* Turns the code that calls it into the first task, named "main", and creates
 * the idle task. Requires timer_init() and the heap. */
void sched_init(void);

/* Starts entry(arg) as a new task with its own 16 KiB stack, which has an
 * unmapped page below it. Runs at once if its priority is above the caller's.
 * name is kept as a pointer, so pass a literal. Returns the task's id, which
 * is never 0 (main's), or -1 if memory ran out. */
int sched_create(const char *name, task_entry_t entry, void *arg, uint32_t priority);
/* The same with a stack of stack_size bytes (at least the usual 64 KiB):
 * for a task that runs something deep, like a page's scripts. */
int sched_create_sized(const char *name, task_entry_t entry, void *arg, uint32_t priority, uint32_t stack_size);

/* Goes to the back of the queue for the caller's own priority. */
void sched_yield(void);

/* Sleeps until ticks more ticks have passed, or until timer_ticks() reaches
 * tick. */
void sched_sleep(uint64_t ticks);
void sched_sleep_until(uint64_t tick);

/* Blocks the caller on q until sched_wake_all(q), or until timeout_ticks have
 * passed (0: no timeout). Returns 1 if woken, 0 on the timeout.
 *
 * Race-free by contract: check the condition and call this with interrupts
 * closed, in one section. An interrupt that makes the condition true can then
 * not fall between the check and the sleep - it runs after the task is on
 * the queue, and wakes it. Interrupts are as the caller had them on return. */
int sched_wait(waitq_t *q, uint64_t timeout_ticks);

/* Makes every task on q ready. Callable from an interrupt handler. A woken
 * task of higher priority than the caller runs at once. */
void sched_wake_all(waitq_t *q);

/* Ends task id, wherever it is: ready, sleeping or waiting. Its memory is
 * freed by idle, as for a task that ended itself. The caller ends if it is
 * id. -1 for an unknown id, idle, or main. */
int sched_kill(uint32_t id);

/* A copy of every live task, for ps and top. Returns how many were written. */
#define SCHED_SNAPSHOT_MAX 32

typedef struct {
    uint32_t id;
    uint8_t  prio;
    uint8_t  state;         /* SCHED_STATE_* */
    char     name[16];
    uint64_t ticks_run;     /* ticks charged to it */
    uint64_t switches_in;   /* times it was switched to */
    uint64_t spawn_tick;
    uint32_t stack_used;    /* high-water mark, bytes */
    int      has_own_stack; /* 0 for main, on the boot stack */
    uint8_t  cpu;           /* where it runs: 0, or a worker (smp.h) */
} task_info_t;

int sched_snapshot(task_info_t *out, int max);

int         sched_task_alive(uint32_t id);
int         sched_running(void);    /* sched_init() has run */
uint32_t    sched_current_id(void);

/* Task-local slots: a few pointers each task has its own of, swapped on
 * every switch. A task starts with its creator's. */
#define SCHED_TLS_SLOTS 4
#define SCHED_TLS_TERM  0 /* the terminal it writes to (terminal.c) */
#define SCHED_TLS_SHELL 1 /* the shell it belongs to (shell.c) */
#define SCHED_TLS_INPUT 2
#define SCHED_TLS_PROC  3 /* the process this task is, if it is one */ /* the input queue it reads keys from (input.c) */
extern void **sched_tls;
uint64_t    sched_switch_count(void);
uint64_t    sched_idle_ticks(void); /* ticks idle was charged: what was not load */
const char *sched_state_name(uint8_t state);

/* Ends the calling task. Returning from its entry function does the same. */
void sched_exit(void) __attribute__((noreturn));

/* Floating point for programs. sched_fpu_boot() turns the x87 and SSE on, on
 * CPU 0 before the others start (they copy its CR0 and CR4).
 * sched_fpu_init() gives the calling task registers of its own - a program,
 * before it first enters ring 3 - saved and loaded as it moves between
 * CPUs. 0 if there was no memory. */
void sched_fpu_boot(void);
int  sched_fpu_init(void);
/* A kernel task's own x87 and SSE registers, loaded whenever it runs, for
 * the code compiled with SSE (the JavaScript engine): 0 if no memory. See
 * the FPU section of sched.c for why it is safe. sched_fpu_mine() says
 * whether the calling task has them, for the checks before that code. */
int  sched_fpu_kernel(void);
int  sched_fpu_mine(void);

/* For a task that has to do something every so many ticks, like a frame of a
 * game. sched_set_period() makes now the start of the first period. Each
 * sched_wait_period() then sleeps until the next one starts.
 *
 * The end of a period is also its deadline. A task that calls in too late gets
 * back the number of periods it missed, and resumes at the next boundary
 * still ahead: the schedule keeps its phase instead of sliding. 0 means on
 * time. */
void     sched_set_period(uint64_t ticks);
/* Periodic, and scheduled by deadline: the task joins the EDF band, where
 * of the ready tasks the one whose period ends soonest runs - so a set of
 * them meets every deadline whenever it needs no more than all the CPU,
 * where fixed priorities can miss them from about 70% on. */
void     sched_set_edf(uint64_t ticks);

/* The running task's address space (vmm.h), loaded now and at each switch
 * back to it; 0 for the kernel's. */
void     sched_set_space(uint64_t space);

/* -- programs on the other CPUs (smp.h) ---------------------------------------- */

/* Into ring 3 with this frame: on CPU 0, or handed to a worker if there are
 * any. Every return to a program goes this way, its first one included. */
void sched_enter_user(interrupt_frame_t *frame) __attribute__((noreturn));
/* The flag that asks the calling task's program to stop (Ctrl+C): a worker
 * looks at it on its every tick. */
void sched_set_stop(volatile int *flag);
/* The system calls a worker may answer itself, without CPU 0: 1 if it did. */
extern int (*sched_worker_syscall)(void **tls, interrupt_frame_t *frame);
/* For cpus: what a worker is running, and how long it has run programs, in
 * TSC cycles. 0 if there is no such worker. */
int sched_cpu_info(int cpu, uint64_t *busy_cycles, char *running, int cap);

extern volatile int sched_workers;                     /* worker CPUs running */
void               sched_workers_prepare(void);       /* on CPU 0, before they start */
void               sched_worker_start(int cpu);       /* on the worker, at the end of its start */
void               sched_worker_idle(int cpu) __attribute__((noreturn)); /* its idle loop */
interrupt_frame_t *sched_worker_interrupt(interrupt_frame_t *frame);
interrupt_frame_t *sched_to_user(interrupt_frame_t *frame);
void               sched_after_switch(void);          /* isr_common, once on the next stack */
uint64_t sched_wait_period(void);

/* Between these two, the calling task is not switched away from. Interrupts
 * stay open, so ticks are still counted on time; only the switch waits. That
 * is why the allocators use this and not cli: their work takes too long to
 * hold a tick back for. They nest. Sleeping inside is an error and halts. */
void sched_preempt_disable(void);
void sched_preempt_enable(void);

/* How many ticks arrived while the calling task was running. */
uint64_t sched_ticks_used(void);

/* Tasks that exist, including main, idle, and ended ones not yet freed. */
uint32_t sched_task_count(void);

/* The longest the scheduler has kept interrupts closed outside an interrupt
 * handler, in TSC cycles. */
uint64_t sched_longest_section(void);

/* For the fault dump. "none" before sched_init(). */
const char *sched_current_name(void);

/* -- called by the interrupt layer ------------------------------------------ */

/* From the tick handler: charges the running task for the tick, wakes the
 * sleepers that are due, and asks for a switch. */
void sched_tick(void);

/* At the end of every interrupt, with the frame of what it interrupted.
 * Returns the frame to resume: the same one, or another task's. */
interrupt_frame_t *sched_switch(interrupt_frame_t *frame);

/* Fair sharing, register preservation, periodic release, deadline misses,
 * and the cost of a switch with 2 and with 32 tasks. Takes about a second.
 * Halts on failure. */
void sched_self_test(void);

#endif /* NYRF_SCHED_H */
