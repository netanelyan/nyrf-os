/* Local APIC - the per-CPU interrupt controller that replaces the 8259s.
 *
 * Every core has one. It receives interrupts - from the IO APIC, from other
 * cores, from its own timer - and presents them to its core by vector
 * number, with priorities, and it is what the core acknowledges once a
 * handler is done (end of interrupt, EOI). The timer that drives the scheduler
 * is one of its registers; kernel/time/timer.c calibrates and starts it.
 *
 * It is programmed through a 4 KiB page of memory-mapped registers whose
 * physical address is in MSR 0x1B. Those registers are not memory: a read can
 * have side effects and a cached write might never arrive, so the page is
 * mapped uncached (VMM_NOCACHE).
 */
#ifndef NYRF_LAPIC_H
#define NYRF_LAPIC_H

#include <stdint.h>

/* Vectors the APIC itself uses. The top of the range, because the APIC
 * prioritises by vector / 16 and these should outrank every device.
 *
 * The spurious vector's low four bits are hard-wired to 1 on older CPUs, so
 * it is 0xFF rather than any other value: the one choice that reads back
 * unchanged on every generation. */
#define LAPIC_VECTOR_SPURIOUS 0xFF
#define LAPIC_VECTOR_ERROR    0xFE
#define LAPIC_VECTOR_SELFTEST 0xF0
#define LAPIC_VECTOR_TIMER    0xE0

/* The low word of an IPI: what it is (fixed vector, INIT, Startup), asserted. */
#define LAPIC_ICR_FIXED   0x4000u
#define LAPIC_ICR_INIT    0x4500u
#define LAPIC_ICR_STARTUP 0x4600u /* | the start page's number */

/* Enables the Local APIC: globally through the MSR, then in software
 * through the spurious vector register, with the timer and LINT0 masked and
 * an error handler installed. madt_address is what ACPI reported, for a
 * cross-check against the MSR. Requires vmm_init() and idt_init(). Halts if
 * the CPU has no APIC. */
void lapic_init(uint64_t madt_address);

/* Signals end of interrupt. Every handler for an APIC-delivered interrupt
 * calls this exactly once - except the spurious one, which must not. */
void lapic_eoi(void);

uint32_t lapic_id(void);

/* Spurious interrupts seen since boot: an interrupt raised and then
 * withdrawn before delivery. A few are harmless; a stream would mean a
 * device line misconfigured. */
uint32_t lapic_spurious_count(void);

/* Sends this CPU an interrupt on LAPIC_VECTOR_SELFTEST, enables interrupts
 * just long enough to take it, and checks that the handler ran once and the
 * EOI cleared it. Proves, end to end, that delivery, the stub's iretq return
 * path, handler registration and the EOI all work - without needing any
 * device. Halts on failure. */
void lapic_self_test(void);

/* The APIC's own timer. It sits inside the core, so reading it and taking its
 * interrupt never wait for a bus.
 *
 * Starts a count that raises nothing, to measure the timer's frequency with:
 * nobody knows it in advance. It lasts 2^32 timer clocks, seconds on any
 * machine. */
void lapic_timer_count_start(void);

/* Raises vector every count timer clocks from now on. */
void lapic_timer_start(uint8_t vector, uint32_t count);
void lapic_timer_deadline(uint8_t vector); /* then wrmsr(0x6E0, tsc) arms each tick */

/* Timer clocks since the count last started over. After lapic_timer_start()
 * that is the time since the latest tick was due, whether or not its
 * interrupt has been delivered yet. */
uint32_t lapic_timer_count(void);

/* Another CPU's own Local APIC, enabled the way lapic_init() enables CPU 0's
 * (smp.c). The registers are at the same address on every CPU. */
void lapic_init_ap(void);

/* An IPI to the CPU with this APIC id; low is LAPIC_ICR_* | vector. */
void lapic_send_ipi(uint32_t apic_id, uint32_t low);

#endif /* NYRF_LAPIC_H */
