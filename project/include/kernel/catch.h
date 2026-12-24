/* A way back from a CPU fault, for a kernel task running code nobody can
 * vouch for: a web page's scripts, on an engine as young as this one.
 * Every task runs in ring 0, so a fault anywhere otherwise ends the
 * machine (idt.c halts). A task that has said where to go back to is sent
 * back there instead, as longjmp would, with the fault in the log, and
 * decides itself what of its work to abandon.
 *
 * Only where that is safe: a fault taken with interrupts on and outside
 * any section with preemption off (the heap's), so no lock or list of the
 * kernel's is left halfway; never a double fault, an NMI or a machine
 * check. Whatever the task's own code held - a page's lock, an engine's
 * memory - is the task's to let go of, or to leave alone.
 *
 *     fault_catch_t c;
 *     if (fault_catch(&c) != 0) {
 *         ... a fault came back here: c.vector, c.fault_rip, c.addr ...
 *         return;
 *     }
 *     fault_catch_arm(&c);
 *     ... the work that may fault ...
 *     fault_catch_arm(NULL);
 *
 * A fault disarms it: a second one before the task arms again ends the
 * machine as before. The function that called fault_catch() must not
 * have returned while armed. Variables it changes after the call and
 * reads after a fault must be volatile, as with setjmp. */
#ifndef NYRF_CATCH_H
#define NYRF_CATCH_H

#include <kernel/idt.h>

#include <stdint.h>

typedef struct {
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip; /* catch.asm's offsets: keep first, in this order */
    uint64_t vector;    /* what came back: the exception */
    uint64_t fault_rip; /* the instruction that faulted */
    uint64_t addr;      /* a page fault's address (CR2), else 0 */
} fault_catch_t;

/* 0 when called; 1 when a fault comes back to it (catch.asm). */
int fault_catch(fault_catch_t *c) __attribute__((returns_twice));

/* The calling task's place to come back to; NULL: none (sched.c). */
void fault_catch_arm(fault_catch_t *c);

/* idt.c's, on a kernel task's exception: the task's catch, disarmed, if
 * it has one and coming back is safe; else NULL. */
fault_catch_t *fault_catch_take(const interrupt_frame_t *frame);

#endif /* NYRF_CATCH_H */
