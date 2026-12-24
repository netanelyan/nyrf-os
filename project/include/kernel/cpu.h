/* The handful of x86_64 instructions C cannot express: port I/O, model-
 * specific registers, CPUID and the control registers.
 *
 * Gathered here because from this step on more than one file needs them - the
 * PIC and the APIC both talk to hardware through ports or MSRs, and the
 * virtual memory manager reads and writes CR3 and EFER. serial.c keeps its own
 * private outb/inb, because it is also compiled into the bootloader and must
 * not depend on kernel headers beyond its own.
 *
 * Every one of these is volatile asm: none has an output the compiler could
 * see being used, so without volatile it would be free to delete them.
 */
#ifndef NYRF_CPU_H
#define NYRF_CPU_H

#include <stdint.h>

#define MSR_APIC_BASE 0x1B
#define MSR_EFER      0xC0000080

#define RFLAGS_IF     (1ULL << 9)  /* interrupts are delivered                 */
#define EFER_NXE      (1ULL << 11) /* honour the NX bit in page table entries  */
#define CR0_WP        (1ULL << 16) /* ring 0 obeys read-only pages too         */
#define CR4_PGE       (1ULL << 7)  /* global pages; toggling it flushes them   */
#define CR0_MP        (1ULL << 1)  /* WAIT obeys TS                            */
#define CR0_EM        (1ULL << 2)  /* no x87: every FPU instruction faults     */
#define CR0_TS        (1ULL << 3)  /* the next FPU instruction faults          */
#define CR0_NE        (1ULL << 5)  /* FPU errors as #MF, not the old IRQ 13    */
#define CR4_OSFXSR    (1ULL << 9)  /* SSE, and FXSAVE/FXRSTOR with it          */
#define CR4_OSXMMEXCPT (1ULL << 10) /* SSE errors as #XM                       */
#define CR4_LA57      (1ULL << 12) /* five-level paging, which we do not build */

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

/* 32 bits at a time: PCI's configuration space is read and written so. */
static inline void outl(uint16_t port, uint32_t value)
{
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
}

/* The machine off, or reset, after saving what is kept on disk
 * (kernel/dev/power.c). */
int  power_off(void);
void power_reboot(void);

/* A write to an unused port, which takes roughly a microsecond on the ISA
 * bus. The 8259 PIC needs that much time between initialisation words on
 * old hardware; 0x80 is the POST diagnostic port, safe to scribble on. */
static inline void io_wait(void)
{
    outb(0x80, 0);
}

/* MSRs are addressed by number in ECX and carry 64 bits split across EDX:EAX,
 * a 32-bit-era interface that long mode never widened. */
static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ __volatile__("wrmsr"
                         : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static inline void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    __asm__ __volatile__("cpuid"
                         : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                         : "a"(leaf), "c"(0));
}

static inline uint64_t read_cr0(void)
{
    uint64_t v;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(v));
    return v;
}

static inline void write_cr0(uint64_t v)
{
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(v) : "memory");
}

static inline uint64_t read_cr3(void)
{
    uint64_t v;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(v));
    return v;
}

/* "memory" clobber: loading CR3 changes what every pointer means, so the
 * compiler must not move a load or store across it. */
static inline void write_cr3(uint64_t v)
{
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(v) : "memory");
}

static inline uint64_t read_cr4(void)
{
    uint64_t v;
    __asm__ __volatile__("mov %%cr4, %0" : "=r"(v));
    return v;
}

static inline void write_cr4(uint64_t v)
{
    __asm__ __volatile__("mov %0, %%cr4" : : "r"(v) : "memory");
}

/* Drops the one TLB entry for the page containing addr. Needed after changing
 * or removing a mapping that may already be cached; adding a mapping where
 * there was none needs no flush, because a not-present entry is never
 * cached. */
static inline void invlpg(uint64_t addr)
{
    __asm__ __volatile__("invlpg (%0)" : : "r"(addr) : "memory");
}

/* The time stamp counter: one read, a few dozen cycles, no device involved,
 * which is why every measurement in the kernel is made of these.
 *
 * The lfence is what makes it a measurement. rdtsc does not wait for earlier
 * instructions to finish, so without a fence the CPU may read the clock before
 * the work it was supposed to time is done. */
static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t read_rflags(void)
{
    uint64_t v;
    __asm__ __volatile__("pushfq\n\tpopq %0" : "=r"(v));
    return v;
}

/* Device registers, read and written through a mapping vmm_map_phys() made
 * uncached. volatile is what stops the compiler from caching a read, merging
 * two writes, or deleting a write nobody reads back - all of which are legal
 * for ordinary memory and wrong for a device. */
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

/* Closes interrupts and returns what RFLAGS was, for irq_restore(). Saving the
 * old state rather than ending with a plain sti is what lets these nest: a
 * section entered with interrupts already off leaves them off.
 *
 * Every such section is also measured. A tick that arrives while interrupts
 * are off waits for the sti, so the longest section is the worst delay the
 * kernel itself can add to a tick - feature 4, step 6 of the research
 * document asks for it "measured, not estimated". The outermost irq_save() -
 * the one that found interrupts open - stamps the start; the matching
 * irq_restore() keeps the maximum. A section that blocks in the middle, as
 * sched_wait() and sleeping do, is closed and reopened by sched_switch(), so
 * time spent asleep is not counted. Defined in kernel/time/stats.c. */
extern uint64_t cpu_irqoff_start;
extern uint64_t cpu_irqoff_max;

static inline uint64_t irq_save(void)
{
    const uint64_t flags = read_rflags();
    __asm__ __volatile__("cli" : : : "memory");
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
    return (read_rflags() & RFLAGS_IF) != 0;
}

/* The spin-wait hint: tells the CPU this is a busy loop, which saves power
 * and stops a hyperthreaded sibling from being starved. */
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
