/* CPU primitives every driver in POC 2 needs: port I/O, model-specific
 * registers, the time-stamp counter, memory-mapped I/O and the interrupt
 * flag.
 *
 * All of these are single instructions with no C spelling, so each is a small
 * inline asm wrapper. They live in one header rather than being re-declared
 * per driver (as kernel/dev/serial.c still does, because that file is also
 * compiled into the bootloader and keeps its own copies on purpose).
 *
 * Everything here is static inline: there is no function to call, the
 * instruction is emitted at the call site, and a timing measurement around a
 * rdtsc does not also measure a call and a return.
 */
#ifndef NYRF_CPU_H
#define NYRF_CPU_H

#include <stdint.h>

/* -- port I/O --------------------------------------------------------------
 *
 * The x86 I/O address space is separate from memory and only reachable with
 * in/out. "Nd" allows an 8-bit immediate port or DX; "a" pins the value to
 * AL, the only register outb can source from. volatile because the
 * instruction's effect is invisible to the compiler. */

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* A write to port 0x80, the POST diagnostic port, which nothing decodes. It
 * takes roughly a microsecond on real hardware, and the legacy controllers
 * (8259, 8042, CMOS) were designed assuming the CPU could not talk to them
 * faster than that. */
static inline void io_wait(void)
{
    outb(0x80, 0);
}

/* -- MSRs ------------------------------------------------------------------
 *
 * rdmsr/wrmsr take the register number in ECX and the 64-bit value split
 * across EDX:EAX - a 32-bit interface that outlived the 32-bit CPUs. */

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ __volatile__("wrmsr"
                         :
                         : "c"(msr), "a"((uint32_t)value),
                           "d"((uint32_t)(value >> 32)));
}

/* -- time-stamp counter ----------------------------------------------------
 *
 * The cheapest clock on the machine: one instruction, no I/O, readable from
 * an interrupt handler without disturbing anything. Its rate is unknown until
 * kernel/time/clock.c measures it against the HPET, which is why raw TSC
 * values flow through the measurement code and are only converted to time
 * when something is printed.
 *
 * Not serialising: the CPU may execute it a little out of order with the
 * instructions around it. At the microsecond scale this kernel measures, that
 * is noise well below anything reported. */
static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* -- memory-mapped I/O -----------------------------------------------------
 *
 * The LAPIC, the IO APIC and the HPET are registers that happen to live at
 * memory addresses. volatile is what stops the compiler from caching a read,
 * merging two writes, or deleting a write nobody reads back - all of which
 * are legal for ordinary memory and wrong for a device.
 *
 * The addresses are physical. They work as pointers only because the
 * firmware's identity map is still in force; see kernel/mm/pmm.c. */

static inline uint32_t mmio_read32(uint64_t addr)
{
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static inline void mmio_write32(uint64_t addr, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)addr = value;
}

static inline uint64_t mmio_read64(uint64_t addr)
{
    return *(volatile uint64_t *)(uintptr_t)addr;
}

static inline void mmio_write64(uint64_t addr, uint64_t value)
{
    *(volatile uint64_t *)(uintptr_t)addr = value;
}

/* -- the interrupt flag ----------------------------------------------------
 *
 * On a single core, "interrupts off" is the entire locking story: nothing
 * else can run until they are back on. irq_save() returns the old RFLAGS and
 * disables; irq_restore() re-enables only if they were enabled before. That
 * pairing nests correctly - an inner save/restore inside an outer one leaves
 * interrupts off - which a bare cli/sti pair would not.
 *
 * The "memory" clobbers are the part that is easy to miss. Without them the
 * compiler is free to move loads and stores of shared data across the cli or
 * the sti, outside the region they were meant to be protected by. */

#define RFLAGS_IF (1ULL << 9)

/* Every interrupts-off section is also measured. A tick that arrives while
 * interrupts are off waits for the sti, so the longest such section is the
 * worst delay the kernel itself can add to a tick - the research document
 * asks for exactly this to be "measured, not estimated" (feature 4, step 6).
 *
 * The outermost irq_save() - the one that found interrupts enabled - stamps
 * the start; the matching irq_restore() measures and keeps the maximum. Both
 * run with interrupts off, so neither needs protecting. A section that blocks
 * in the middle (sched_wait() is called inside one) is closed and reopened by
 * the scheduler at the switch, in sched_maybe_switch(); otherwise the time the
 * task spent asleep would be counted as interrupts-off.
 *
 * Defined in kernel/time/stats.c; read through stats.h. */
extern uint64_t cpu_irqoff_start;
extern uint64_t cpu_irqoff_max;

static inline uint64_t irq_save(void)
{
    uint64_t flags;
    __asm__ __volatile__("pushfq\n\tpopq %0\n\tcli" : "=r"(flags) : : "memory");
    if (flags & RFLAGS_IF) {
        cpu_irqoff_start = rdtsc();
    }
    return flags;
}

static inline void irq_restore(uint64_t flags)
{
    if (flags & RFLAGS_IF) {
        const uint64_t held = rdtsc() - cpu_irqoff_start;
        if (held > cpu_irqoff_max) {
            cpu_irqoff_max = held;
        }
        __asm__ __volatile__("sti" : : : "memory");
    }
}

static inline int irq_enabled(void)
{
    uint64_t flags;
    __asm__ __volatile__("pushfq\n\tpopq %0" : "=r"(flags));
    return (flags & RFLAGS_IF) != 0;
}

/* The spin-wait hint. Tells the CPU this is a busy loop, which saves power on
 * real hardware and stops a hyperthreaded sibling from being starved. */
static inline void cpu_pause(void)
{
    __asm__ __volatile__("pause");
}

/* cli as well as hlt, in a loop: an NMI resumes execution after hlt, and the
 * point of this function is that nothing resumes. */
__attribute__((noreturn)) static inline void cpu_halt_forever(void)
{
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

#endif /* NYRF_CPU_H */
