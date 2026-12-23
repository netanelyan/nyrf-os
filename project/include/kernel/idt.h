/* Interrupt Descriptor Table.
 *
 * The IDT is the CPU's jump table for everything that interrupts normal
 * execution: faults raised by an instruction, traps like int3, non-maskable
 * interrupts, and the hardware IRQs the APIC delivers. Each of its 256
 * entries is a gate naming a handler address and the privilege to enter it
 * with.
 *
 * Until idt_init() runs, the kernel is living on the IDT the UEFI firmware
 * built - or, after gdt_init() reloaded the segment registers, on one whose
 * code selector no longer means what the firmware intended. Either way the
 * first fault would be unrecoverable and silent: no handler, no message, and
 * then a triple fault resetting the machine. Installing the table turns every
 * such fault into a register dump on the serial line instead.
 *
 * POC 2 splits the table in two, and the split is the important thing about
 * this file:
 *
 *   0-31     CPU exceptions. Fatal: exception_dispatch() prints the machine
 *            state and halts. Nothing in this kernel can repair a fault.
 *   32-255   interrupts. Each lands in irq_dispatch(), which runs whatever
 *            handler was registered for the vector and then gives the
 *            scheduler the chance to resume a different task. That return
 *            path is the context switch - see isr.asm.
 */
#ifndef NYRF_IDT_H
#define NYRF_IDT_H

#include <stdint.h>
#include <stddef.h>

/* The exception vectors this kernel names explicitly. The rest are identified
 * by number and by the table in idt.c. */
#define IDT_VECTOR_DIVIDE_ERROR 0
#define IDT_VECTOR_DOUBLE_FAULT 8
#define IDT_VECTOR_PAGE_FAULT   14

/* -- the interrupt vector map ----------------------------------------------
 *
 * Chosen rather than inherited, so every vector that can fire is named here.
 *
 * 0x20-0x2F is where the legacy 8259 PIC is moved before being masked.
 * Out of the box it delivers on 0x08-0x0F, on top of the CPU exceptions, so a
 * stray PIC interrupt would be reported as a double fault. Nothing is
 * registered here on purpose: if one ever arrives, irq_dispatch() reports it
 * by number instead of misdiagnosing it.
 *
 * 0x30-0x3F carries the sixteen ISA IRQs as the IO APIC routes them, vector
 * = 0x30 + IRQ, so a vector number read in a log tells you the IRQ.
 *
 * The timer sits at 0xE0, above every device. The local APIC delivers the
 * highest pending vector first, so when a keystroke and a tick are pending at
 * the same moment, the tick wins: device interrupts can never add their
 * handling time to the tick's latency. That is the timing-consistency goal
 * expressed as a vector number.
 *
 * 0xFF is the APIC spurious vector. Its low four bits must be ones on older
 * APICs, and it must never be acknowledged - see apic.h. */
#define IDT_VECTOR_PIC_BASE   0x20
#define IDT_VECTOR_IRQ_BASE   0x30
#define IDT_VECTOR_KEYBOARD   (IDT_VECTOR_IRQ_BASE + 1)  /* ISA IRQ 1, PS/2   */
#define IDT_VECTOR_COM1       (IDT_VECTOR_IRQ_BASE + 4)  /* ISA IRQ 4, 16550 */
#define IDT_VECTOR_MOUSE      (IDT_VECTOR_IRQ_BASE + 12) /* ISA IRQ 12, PS/2 aux */
#define IDT_VECTOR_YIELD      0x81                       /* int $0x81, see sched.h */
#define IDT_VECTOR_TIMER      0xE0                       /* local APIC timer */
#define IDT_VECTOR_SPURIOUS   0xFF

/* Everything the stubs in isr.asm leave on the stack, in the order it lands
 * there. This structure is not a hardware layout but an ABI between that file
 * and this one, and it is just as unforgiving: the field order here has to
 * mirror the push order there exactly, in reverse.
 *
 * Reading it from the top down is reading the stack from its lowest address
 * upwards. The common stubs push RAX first and R15 last, so R15 sits lowest
 * and comes first here. Above the registers sit the vector and error code the
 * stub pushed, and above those the frame the CPU itself pushed on entry.
 *
 * In long mode the CPU always pushes SS and RSP, even when the interrupt does
 * not change privilege level - unlike 32-bit protected mode, where they appear
 * only on a ring change. That is why rsp and ss can be read unconditionally,
 * and why one iretq can resume a task at any stack pointer at all.
 *
 * This is also the complete saved state of a task that is not running. The
 * scheduler stores a pointer to one of these per task; resuming the task is
 * pointing RSP at it and letting the stub pop it. kernel/sched/sched.c builds
 * the first one for each new task by hand.
 */
typedef struct {
    /* Pushed by the common stubs, in reverse of this order. */
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rbp;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rbx;
    uint64_t rax;

    /* Pushed by the per-vector stub. */
    uint64_t vector;
    uint64_t error_code; /* the CPU's on eight vectors, a dummy 0 on the rest */

    /* Pushed by the CPU. */
    uint64_t rip;        /* the faulting instruction, or the one after it */
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} interrupt_frame_t;

/* Asserted rather than trusted, because nothing else would catch a mismatch:
 * adding a field here without adding a push there produces a handler that
 * prints plausible-looking nonsense, shifted by one register - and a context
 * switch that resumes a task with its registers rotated. The offsets pin the
 * three boundaries that matter - where the registers start, where the stub's
 * own pushes begin, and where the CPU's frame begins. */
_Static_assert(sizeof(interrupt_frame_t) == 176, "interrupt_frame_t must match the push order in isr.asm");
_Static_assert(offsetof(interrupt_frame_t, r15) == 0, "r15 must be pushed last");
_Static_assert(offsetof(interrupt_frame_t, rax) == 112, "rax must be pushed first");
_Static_assert(offsetof(interrupt_frame_t, vector) == 120, "vector follows the saved registers");
_Static_assert(offsetof(interrupt_frame_t, rip) == 136, "the CPU frame follows the error code");
_Static_assert(offsetof(interrupt_frame_t, ss) == 168, "ss is the top of the CPU frame");

/* An interrupt handler. Runs with interrupts disabled (every gate is an
 * interrupt gate), on the stack of whichever task was interrupted, and must
 * be short: every cycle spent here is added to the latency of whatever the
 * scheduler wants to run next.
 *
 * Handlers for APIC-delivered vectors acknowledge their own interrupt with
 * lapic_eoi(). That is left to them rather than done centrally because the
 * spurious vector and the software yield vector must not be acknowledged. */
typedef void (*irq_handler_t)(interrupt_frame_t *frame);

/* Builds the 256-entry table, points every vector at a stub, and loads it with
 * lidt. Also brings up the TSS first, because gate 8 refers to an IST slot and
 * that slot has to exist before the gate can name it. */
void idt_init(void);

/* The one way the rest of the kernel attaches code to a vector (feature 2,
 * step 8 of the research document). Vectors below 32 are refused: those are
 * CPU exceptions, and they stay fatal. */
void idt_register(uint8_t vector, irq_handler_t handler);

/* The single C entry point for vectors 0-31. Called from isr_common in
 * isr.asm with a pointer to the frame described above. Never returns. */
void exception_dispatch(interrupt_frame_t *frame);

/* The single C entry point for vectors 32-255, called from irq_common.
 *
 * Returns the frame to resume. Usually that is the frame it was given; when
 * the scheduler decides to switch, it is another task's saved frame on
 * another task's stack, and irq_common loads it into RSP before popping. */
interrupt_frame_t *irq_dispatch(interrupt_frame_t *frame);

#endif /* NYRF_IDT_H */
