/* Interrupt Descriptor Table.
 *
 * The IDT is the CPU's jump table for everything that interrupts normal
 * execution: faults raised by an instruction, traps like int3, non-maskable
 * interrupts, and later the hardware IRQs the APIC delivers. Each of its 256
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
 * Vectors 0-31 are the CPU's exceptions. 32-255 are free for hardware and
 * software interrupts, and the rest of the kernel claims them through
 * idt_register_handler() rather than by touching the table: the PIC's lines
 * land at 32-47 (and are masked), the APIC test vector and its spurious and
 * error vectors sit near the top.
 *
 * Every gate points at its own stub in isr.asm, permanently. What registration
 * changes is the C function that stub's dispatch calls - a handler cannot be
 * a gate target directly, because it is an ordinary C function and the CPU
 * does not call it like one.
 */
#ifndef NYRF_IDT_H
#define NYRF_IDT_H

#include <stdint.h>
#include <stddef.h>

/* The vectors this kernel names explicitly. The rest are identified by number
 * and by the table in idt.c. */
#define IDT_VECTOR_DIVIDE_ERROR 0
#define IDT_VECTOR_DOUBLE_FAULT 8
#define IDT_VECTOR_PAGE_FAULT   14

/* The first vector not reserved for CPU exceptions. */
#define IDT_VECTOR_FIRST_IRQ    32

/* Device interrupts, routed through the IO APIC. 0x20-0x2F belong to the
 * 8259s, masked but still able to raise a spurious interrupt, so the ISA
 * lines start at 0x30, line n on 0x30 + n. All below the timer (0xE0 in
 * lapic.h): the local APIC delivers the highest pending vector first, so
 * when a keystroke and a tick arrive together, the tick goes first. */
#define IDT_VECTOR_IRQ_BASE   0x30
#define IDT_VECTOR_KEYBOARD   (IDT_VECTOR_IRQ_BASE + 1)  /* ISA IRQ 1, PS/2 keyboard */
#define IDT_VECTOR_COM1       (IDT_VECTOR_IRQ_BASE + 4)  /* ISA IRQ 4, 16550       */
#define IDT_VECTOR_MOUSE      (IDT_VECTOR_IRQ_BASE + 12) /* ISA IRQ 12, PS/2 mouse */

/* Everything the stubs in isr.asm leave on the stack, in the order it lands
 * there. A handler may modify it: whatever is in it when the handler returns
 * is what iretq resumes with. This structure is not a hardware layout but an ABI between that file
 * and this one, and it is just as unforgiving: the field order here has to
 * mirror the push order there exactly, in reverse.
 *
 * Reading it from the top down is reading the stack from its lowest address
 * upwards. isr_common pushes RAX first and R15 last, so R15 sits lowest and
 * comes first here. Above the registers sit the vector and error code the stub
 * pushed, and above those the frame the CPU itself pushed on entry.
 *
 * In long mode the CPU always pushes SS and RSP, even when the interrupt does
 * not change privilege level - unlike 32-bit protected mode, where they appear
 * only on a ring change. That is why rsp and ss can be read unconditionally.
 */
typedef struct {
    /* Pushed by isr_common, in reverse of this order. */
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
 * prints plausible-looking nonsense, shifted by one register. The offsets pin
 * the three boundaries that matter - where the registers start, where the
 * stub's own pushes begin, and where the CPU's frame begins. */
_Static_assert(sizeof(interrupt_frame_t) == 176, "interrupt_frame_t must match the push order in isr.asm");
_Static_assert(offsetof(interrupt_frame_t, r15) == 0, "r15 must be pushed last");
_Static_assert(offsetof(interrupt_frame_t, rax) == 112, "rax must be pushed first");
_Static_assert(offsetof(interrupt_frame_t, vector) == 120, "vector follows the saved registers");
_Static_assert(offsetof(interrupt_frame_t, rip) == 136, "the CPU frame follows the error code");
_Static_assert(offsetof(interrupt_frame_t, ss) == 168, "ss is the top of the CPU frame");

/* Builds the 256-entry table, points every vector at a stub, and loads it with
 * lidt. Also brings up the TSS first, because gate 8 refers to an IST slot and
 * that slot has to exist before the gate can name it. */
void idt_init(void);

/* A registered handler. Runs with interrupts disabled (every gate is an
 * interrupt gate) and must be short: whatever time it takes is added directly
 * to the latency of whatever it interrupted. A hardware IRQ handler is also
 * responsible for its own end-of-interrupt. */
typedef void (*interrupt_handler_t)(interrupt_frame_t *frame);

/* Installs handler for vector, replacing any previous one; NULL removes it.
 * The single place the rest of the kernel touches interrupt routing - the
 * scheduler's timer tick and the input layer will both come through here.
 *
 * An exception vector can be claimed too (the page fault handler will be,
 * once there is something to page in); if its handler returns, the faulting
 * instruction is retried. */
void idt_register_handler(uint8_t vector, interrupt_handler_t handler);

/* The single C entry point for every vector. Called from isr_common in
 * isr.asm with a pointer to the frame described above; declared here because
 * that file and this structure are two halves of one contract. Returns only
 * if a registered handler dealt with the vector; otherwise dumps the
 * registers and halts.
 *
 * Returns the frame isr_common resumes, which belongs to another task if the
 * scheduler decided to switch. */
interrupt_frame_t *interrupt_dispatch(interrupt_frame_t *frame);

/* Processes (kernel/proc/): int 0x80 from ring 3; a CPU exception in ring 3;
 * and every return to ring 3, where a process asked to end does. */
extern interrupt_handler_t idt_syscall_handler;
extern void (*idt_user_fault)(interrupt_frame_t *frame);
extern void (*idt_user_return)(interrupt_frame_t *frame);
extern uint64_t idt_fault_address; /* CR2 of the fault idt_user_fault is told of */

void idt_load(void);                                                    /* on another CPU */
void idt_home_entry(interrupt_frame_t *frame, uint64_t fault_address); /* sched.c */

#endif /* NYRF_IDT_H */
