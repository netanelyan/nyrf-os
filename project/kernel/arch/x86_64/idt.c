/* Interrupt Descriptor Table - construction, loading, handler registration,
 * and the one C function every vector arrives at. See kernel/idt.h for why the kernel needs a table
 * of its own, and isr.asm for why the entry stubs cannot be written in C. */

#include <kernel/smp.h>
#include <kernel/catch.h>
#include <kernel/idt.h>
#include <kernel/gdt.h>
#include <kernel/tss.h>
#include <kernel/cpu.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/stats.h>

/* One IDT gate, 16 bytes in long mode - twice the width of a GDT entry,
 * because a handler address is 64 bits and there was nowhere left in the
 * original 8-byte layout to put the top half. The result is the same kind of
 * historical scattering the GDT entry suffers from: the offset arrives in
 * three pieces, low, middle and high, with the selector and the attributes
 * wedged between the first two.
 *
 *   bits   0-15   offset  0-15
 *   bits  16-31   code segment selector
 *   bits  32-34   IST index, 0 for "do not switch stacks"
 *   bits  35-39   zero
 *   bits  40-47   type and attributes
 *   bits  48-63   offset 16-31
 *   bits  64-95   offset 32-63
 *   bits  96-127  reserved, must be zero
 */
typedef struct {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;       /* low 3 bits only; the rest must be zero */
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed)) idt_gate_t;

_Static_assert(sizeof(idt_gate_t) == 16, "an IDT gate must be exactly 16 bytes");

/* What lidt reads, identical in shape to the GDTR image: a 2-byte limit
 * followed by an 8-byte base, where the limit is the offset of the last valid
 * byte rather than the size. */
typedef struct {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed)) idt_ptr_t;

_Static_assert(sizeof(idt_ptr_t) == 10, "the IDTR image must be 10 bytes");

/* -- type and attribute byte ------------------------------------------------
 *
 *   bit 7    P     present
 *   bits 6-5       DPL, the lowest privilege level allowed to enter this gate
 *                  through a software int instruction
 *   bit 4          zero, marking this a system descriptor rather than a
 *                  code or data segment
 *   bits 3-0       gate type
 *
 * The two gate types differ in one bit and in one behaviour: an interrupt gate
 * clears IF on entry, a trap gate leaves it alone. Interrupt gates throughout
 * here, which costs nothing while interrupts are masked anyway but is the
 * right default - a handler that can itself be interrupted needs to be
 * reentrant, and none of these are.
 *
 * DPL 0 means ring 3 cannot reach any of these with `int N`. That is what we
 * want for exceptions: a fault raised by the hardware is delivered regardless
 * of DPL, so ring 0 handling is unaffected, but userspace cannot forge a
 * page fault by executing `int 14`.
 */
#define GATE_PRESENT   0x80
#define GATE_DPL0      0x00
#define GATE_SYSTEM    0x00 /* bit 4 clear: not a code/data segment */
#define GATE_TYPE_INT  0x0E
#define GATE_TYPE_TRAP 0x0F

#define GATE_KERNEL_INT (GATE_PRESENT | GATE_DPL0 | GATE_SYSTEM | GATE_TYPE_INT) /* 0x8E */

/* Only the low three bits of the IST byte are the index; the rest are reserved
 * and must be zero. Masking rather than trusting the caller. */
#define GATE_IST_MASK 0x07

#define IDT_ENTRIES 256

/* Both must outlive idt_init(), for the same reason the GDT must outlive
 * gdt_init(): IDTR holds a pointer and the CPU keeps reading through it. A
 * local would be a stack frame that is already gone by the first fault.
 *
 * static also puts the table in .bss, which the ELF loader zero-fills - so the
 * reserved field of every gate is correct before a single one is written. */
static idt_gate_t idt[IDT_ENTRIES];
static idt_ptr_t  idtr;

/* kernel/arch/x86_64/isr.asm - the addresses of its 256 generated stubs, in
 * vector order. Exported from the assembly as a table because the stubs are
 * generated there by a loop; writing out 256 extern declarations here would
 * be the same typo hazard the loop exists to avoid. */
extern void (*const isr_stub_table[IDT_ENTRIES])(void);

/* The C side of registration, indexed by vector. NULL means "nobody claimed
 * this", which interrupt_dispatch() treats as fatal. In .bss, so all NULL
 * before idt_init() runs. */
static interrupt_handler_t handlers[IDT_ENTRIES];

/* Indexed by vector. Kept in full, including the reserved slots, so that the
 * index is the vector and no arithmetic is needed to look one up. */
static const char *const exception_name[32] = {
    "#DE divide by zero",
    "#DB debug",
    "NMI non-maskable interrupt",
    "#BP breakpoint",
    "#OF overflow",
    "#BR bound range exceeded",
    "#UD invalid opcode",
    "#NM device not available",
    "#DF double fault",
    "coprocessor segment overrun",
    "#TS invalid TSS",
    "#NP segment not present",
    "#SS stack-segment fault",
    "#GP general protection fault",
    "#PF page fault",
    "reserved (15)",
    "#MF x87 floating-point error",
    "#AC alignment check",
    "#MC machine check",
    "#XM SIMD floating-point error",
    "#VE virtualisation exception",
    "#CP control protection exception",
    "reserved (22)",
    "reserved (23)",
    "reserved (24)",
    "reserved (25)",
    "reserved (26)",
    "reserved (27)",
    "#HV hypervisor injection exception",
    "#VC VMM communication exception",
    "#SX security exception",
    "reserved (31)",
};

/* Splits a handler address across the three offset fields and fills in the
 * rest. ist is 0 for every gate but the double fault. */
static void idt_set_gate(uint8_t vector, void (*handler)(void), uint8_t ist)
{
    const uint64_t offset = (uint64_t)(uintptr_t)handler;

    idt[vector].offset_low  = (uint16_t)(offset & 0xFFFF);
    idt[vector].selector    = GDT_SEL_KERNEL_CODE;
    idt[vector].ist         = (uint8_t)(ist & GATE_IST_MASK);
    idt[vector].type_attr   = GATE_KERNEL_INT;
    idt[vector].offset_mid  = (uint16_t)((offset >> 16) & 0xFFFF);
    idt[vector].offset_high = (uint32_t)(offset >> 32);
    idt[vector].reserved    = 0;
}

void idt_init(void)
{
    /* Before anything else: gate 8 is about to name IST slot 1, and a gate
     * referring to an IST slot that no loaded TSS provides is a fault on
     * delivery rather than a handled exception. The TSS has to be live first.
     *
     * This is also why kernel_main calls only gdt_init() and idt_init() - the
     * dependency belongs here, where it is visible, rather than as a third
     * call in kernel_main that has to be kept in the right order by hand. */
    tss_init();

    /* Every vector gets a gate, including the ones nothing has claimed. An
     * unfilled gate is not inert: it is a not-present gate, so touching it
     * raises #GP, and a #GP whose own gate is missing escalates. With every
     * gate present, an unexpected vector instead reaches interrupt_dispatch()
     * and is reported by number. */
    for (int vector = 0; vector < IDT_ENTRIES; vector++) {
        idt_set_gate((uint8_t)vector, isr_stub_table[vector], 0);
    }

    /* The double fault again, this time on its own stack. See kernel/tss.h
     * for why this one vector is special. */
    idt_set_gate(IDT_VECTOR_DOUBLE_FAULT, isr_stub_table[IDT_VECTOR_DOUBLE_FAULT],
                 TSS_IST_DOUBLE_FAULT);

    /* int 0x80: the system call, the one gate ring 3 may use (DPL 3). */
    idt[0x80].type_attr = GATE_KERNEL_INT | 0x60;

    idtr.limit = (uint16_t)(sizeof(idt) - 1);
    idtr.base  = (uint64_t)(uintptr_t)idt;

    /* "m" rather than "r": lidt takes a memory operand, the 10-byte image
     * itself, not its address in a register. */
    __asm__ __volatile__("lidt %0" : : "m"(idtr));

    serial_printf("[idt]   table at %x, %u entries, limit=%u\n",
                  idtr.base, (uint64_t)IDT_ENTRIES, (uint64_t)idtr.limit);
    serial_printf("[idt]   one stub per vector; gate %u on IST%u\n",
                  (uint64_t)IDT_VECTOR_DOUBLE_FAULT,
                  (uint64_t)TSS_IST_DOUBLE_FAULT);
}

void idt_register_handler(uint8_t vector, interrupt_handler_t handler)
{
    /* One aligned pointer store, which the CPU performs atomically - so even
     * with interrupts enabled, a vector firing during registration sees
     * either the old handler or the new one, never half of each. */
    handlers[vector] = handler;
}

/* Prints what happened and stops - the fate of any vector nobody claimed.
 *
 * Nothing is recoverable at this stage of the kernel: every task runs in ring
 * 0, so a fault in one may have damaged all of them, and there is nothing to
 * page in. So the only useful thing to do is describe the machine's state
 * precisely enough to find the bug from the log, then halt before anything
 * overwrites the evidence.
 *
 * Every argument is cast to uint64_t because serial_printf reads exactly that
 * width for %x and %u and cannot check its own format string - the struct
 * fields are already uint64_t, so the casts appear only where the value is
 * not. */
static void unhandled(interrupt_frame_t *frame)
{
    const char *name = (frame->vector < 32)
                           ? exception_name[frame->vector]
                           : "interrupt with no registered handler";

    /* Whatever is still queued for the serial line first, then this report
     * straight to the wire: the writer task will never run again. */
    serial_panic();
    serial_puts(frame->vector < 32 ? "\n[idt]   *** CPU EXCEPTION - halting ***\n"
                                   : "\n[idt]   *** UNEXPECTED INTERRUPT - halting ***\n");
    serial_printf("[idt]   vector=%u  %s\n", frame->vector, name);
    serial_printf("[idt]   error=%x  task=%s\n", frame->error_code, sched_current_name());

    /* CR2 holds the linear address whose access faulted, and is meaningful
     * only for a page fault. It is a register rather than part of the frame,
     * so it has to be read here - and read before anything else touches
     * memory in a way that could fault again and overwrite it. */
    if (frame->vector == IDT_VECTOR_PAGE_FAULT) {
        uint64_t cr2 = 0;
        __asm__ __volatile__("mov %%cr2, %0" : "=r"(cr2));
        serial_printf("[idt]   CR2=%x  (the address that faulted)\n", cr2);
    }

    serial_printf("[idt]   RIP=%x CS=%x\n", frame->rip, frame->cs);
    serial_printf("[idt]   RSP=%x SS=%x\n", frame->rsp, frame->ss);
    serial_printf("[idt]   RFLAGS=%x\n", frame->rflags);

    serial_printf("[idt]   RAX=%x RBX=%x RCX=%x\n",
                  frame->rax, frame->rbx, frame->rcx);
    serial_printf("[idt]   RDX=%x RSI=%x RDI=%x\n",
                  frame->rdx, frame->rsi, frame->rdi);
    serial_printf("[idt]   RBP=%x R8 =%x R9 =%x\n",
                  frame->rbp, frame->r8, frame->r9);
    serial_printf("[idt]   R10=%x R11=%x R12=%x\n",
                  frame->r10, frame->r11, frame->r12);
    serial_printf("[idt]   R13=%x R14=%x R15=%x\n",
                  frame->r13, frame->r14, frame->r15);

    /* What called what: the kernel-code addresses on the stack, nearest
     * first - return addresses, mostly, for addr2line. A double fault's
     * stack pointer is in the guard page under the stack, so the scan
     * starts at the page above it. */
    extern char __text_start[], __text_end[];
    uint64_t    from = frame->rsp;
    if (frame->vector == 8) {
        from = (from & ~0xFFFULL) + 0x1000;
    }
    if (from >= 0xFFFF800000000000ULL) {
        serial_puts("[idt]   on the stack:");
        int shown = 0;
        for (uint64_t a = from; a < ((from + 0x1000) & ~0xFFFULL) && shown < 32; a += 8) {
            const uint64_t v = *(const uint64_t *)(uintptr_t)a;
            if (v >= (uint64_t)(uintptr_t)__text_start && v < (uint64_t)(uintptr_t)__text_end) {
                serial_printf(" %x", v);
                shown++;
            }
        }
        serial_puts("\n");
    }

    serial_puts("[idt]   halted.\n");

    /* cli as well as hlt: this is the one piece of the kernel that must stay
     * stopped even with interrupts enabled elsewhere. */
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

/* A kernel task's exception, sent back to where the task asked to go
 * (catch.h) when that is safe: 1 if the frame now returns there. Never a
 * double fault, an NMI or a machine check - the machine's, not the task's. */
static int caught(interrupt_frame_t *frame)
{
    const uint64_t v = frame->vector;
    if (v >= 32 || v == 2 || v == IDT_VECTOR_DOUBLE_FAULT || v == 18) {
        return 0;
    }
    fault_catch_t *c = fault_catch_take(frame);
    if (c == NULL) {
        return 0;
    }
    uint64_t cr2 = 0;
    if (v == IDT_VECTOR_PAGE_FAULT) {
        __asm__ __volatile__("mov %%cr2, %0" : "=r"(cr2));
    }
    c->vector    = v;
    c->fault_rip = frame->rip;
    c->addr      = cr2;
    serial_printf("[idt]   vector=%u %s in task %s, RIP=%x CR2=%x error=%x: back to where it asked\n",
                  v, exception_name[v], sched_current_name(), frame->rip, cr2, frame->error_code);

    /* As if fault_catch() had returned again, with 1. */
    frame->rbx = c->rbx;
    frame->rbp = c->rbp;
    frame->r12 = c->r12;
    frame->r13 = c->r13;
    frame->r14 = c->r14;
    frame->r15 = c->r15;
    frame->rsp = c->rsp;
    frame->rip = c->rip;
    frame->rax = 1;
    frame->rflags &= ~(1ULL << 10); /* DF clear, as any call expects it */
    return 1;
}

/* Every vector lands here. The scheduler gets the last word: any handler may
 * have made a task ready, and this is the one place where switching to it is
 * safe, with the old task's state complete in its frame. */
interrupt_handler_t idt_syscall_handler;
void (*idt_user_fault)(interrupt_frame_t *frame);
void (*idt_user_return)(interrupt_frame_t *frame);
uint64_t idt_fault_address;

/* The same table, on another CPU (smp.c). */
void idt_load(void)
{
    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

/* Where a program's system call or fault, taken on a worker CPU, carries on
 * on CPU 0 - sched.c makes the frame that calls this - as if the interrupt
 * had come in here: interrupts closed, the ring 3 frame in hand. */
void idt_home_entry(interrupt_frame_t *frame, uint64_t fault_address)
{
    if (frame->vector == 0x80 && idt_syscall_handler != NULL) {
        idt_syscall_handler(frame);
    } else if (frame->vector < 32 && idt_user_fault != NULL) {
        idt_fault_address = fault_address;
        idt_user_fault(frame); /* does not return */
    }
    if (idt_user_return != NULL) {
        idt_user_return(frame);
    }
    sched_enter_user(frame);
}

interrupt_frame_t *interrupt_dispatch(interrupt_frame_t *frame)
{
    /* On a worker CPU (smp.h): a program, or idle, and nothing else. */
    if (sched_workers != 0 && smp_this_cpu() != 0) {
        return sched_worker_interrupt(frame);
    }
    const interrupt_handler_t handler = handlers[frame->vector & 0xFF];

    /* A process's system call: not an interrupt handler, so not timed as one -
     * it may block, and runs with interrupts on. */
    if (frame->vector == 0x80 && idt_syscall_handler != NULL && (frame->cs & 3) == 3) {
        idt_syscall_handler(frame);
        if (idt_user_return != NULL) {
            idt_user_return(frame);
        }
        return sched_to_user(frame);
    }
    /* Back to ring 3 from the kernel's side of a program, its frame in rdi
     * (sched_enter_user): perhaps on another CPU. */
    if (frame->vector == SCHED_VECTOR_RETURN && (frame->cs & 3) == 0) {
        return sched_to_user((interrupt_frame_t *)(uintptr_t)frame->rdi);
    }
    /* A process's fault ends the process, not the machine. */
    if (frame->vector < 32 && (frame->cs & 3) == 3 && idt_user_fault != NULL) {
        uint64_t cr2 = 0;
        __asm__ __volatile__("mov %%cr2, %0" : "=r"(cr2));
        idt_fault_address = cr2;
        idt_user_fault(frame); /* does not return */
    }

    if (handler != NULL) {
        /* Every handler is timed: the longest one bounds, with the longest
         * interrupts-off section, how late the kernel itself can make a
         * tick (stats.h). */
        const uint64_t t0 = rdtsc();
        handler(frame);
        stats_note_irq(rdtsc() - t0);
        if ((frame->cs & 3) == 3 && idt_user_return != NULL) {
            idt_user_return(frame); /* a process told to end, ends here */
        }
        return sched_switch(frame);
    }
    if (caught(frame)) {
        return frame;
    }
    unhandled(frame);
    return frame; /* not reached */
}
