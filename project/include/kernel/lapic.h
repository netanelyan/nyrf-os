/* Local APIC - the per-CPU interrupt controller that replaces the 8259s.
 *
 * Every core has one. It receives interrupts - from the IO APIC, from other
 * cores, from its own timer - and presents them to its core by vector
 * number, with priorities, and it is what the core acknowledges once a
 * handler is done (end of interrupt, EOI). Roadmap step 5's timer is one of
 * its registers; that is why it comes up now, with the timer still masked.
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

/* Sends this CPU an interrupt on LAPIC_VECTOR_SELFTEST, enables interrupts
 * just long enough to take it, and checks that the handler ran once and the
 * EOI cleared it. Proves, end to end, that delivery, the stub's iretq return
 * path, handler registration and the EOI all work - without needing any
 * device. Halts on failure. */
void lapic_self_test(void);

#endif /* NYRF_LAPIC_H */
