/* The two halves of the APIC interrupt architecture.
 *
 * Local APIC - one per CPU core, inside the core. It is what actually
 * interrupts the CPU: it holds the pending and in-service state, decides
 * which vector is delivered next (highest first), and must be told when a
 * handler is finished (EOI). It also contains a timer, the LAPIC timer, which
 * is the kernel's tick source (feature 4). Its frequency is not published
 * anywhere, which is why kernel/time/clock.c calibrates it.
 *
 * IO APIC - one per machine here, on the chipset. Device interrupt lines come
 * into its pins, and a redirection table says, per pin: which vector, which
 * CPU, edge or level, active high or low, masked or not. It replaces the
 * 8259 PIC's fixed IRQ-to-vector wiring with a programmable one.
 *
 * Both are memory-mapped (MADT gives the addresses), with one exception: if
 * the firmware has switched the local APIC into x2APIC mode, its registers
 * are MSRs instead and the MMIO window is gone. lapic.c handles both, so the
 * rest of the kernel never needs to know which.
 */
#ifndef NYRF_APIC_H
#define NYRF_APIC_H

#include <kernel/acpi.h>

#include <stdint.h>

/* Enables the local APIC with IDT_VECTOR_SPURIOUS as its spurious vector,
 * accepts every priority, masks the timer and LINT0, and retires any
 * interrupt the firmware left in service. madt_phys is the MADT's opinion of
 * the base address, compared against the MSR's and logged. */
void lapic_init(uint64_t madt_phys);

/* End of interrupt: tells the local APIC the highest-priority in-service
 * vector is done, so it can deliver that vector or a lower one again. Every
 * handler for an APIC-delivered interrupt calls this exactly once.
 *
 * Never for the spurious vector: the APIC did not mark it in service, so an
 * EOI would retire some other, genuine interrupt instead. */
void lapic_eoi(void);

/* This core's APIC ID, the address the IO APIC delivers to. */
uint32_t lapic_id(void);

/* How many spurious interrupts have arrived. Nonzero is not an error, but a
 * steadily climbing count would point at an interrupt being withdrawn. */
uint32_t lapic_spurious_count(void);

/* -- the LAPIC timer -------------------------------------------------------
 *
 * A 32-bit down-counter clocked at the APIC bus/crystal frequency divided by
 * a fixed 16 (LAPIC_TIMER_DIVIDE). One-shot counts down once and stops;
 * periodic reloads the initial count and fires every time it reaches zero. */

#define LAPIC_TIMER_DIVIDE 16

/* Starts a masked one-shot count from `count`. For calibration: the counter
 * runs even though no interrupt will be delivered. */
void     lapic_timer_oneshot(uint32_t count);
uint32_t lapic_timer_current(void);

/* Fires `vector` every `count` timer clocks, until stopped. */
void     lapic_timer_periodic(uint8_t vector, uint32_t count);
void     lapic_timer_stop(void);

/* -- the IO APIC ---------------------------------------------------------- */

/* Takes the IO APIC from the MADT and masks every pin. Nothing reaches the CPU
 * from a device until ioapic_route_isa() unmasks its pin. */
void ioapic_init(const acpi_madt_info_t *madt);

/* Delivers ISA IRQ `irq` as `vector` to the local APIC `dest`, honouring the
 * MADT's override for that IRQ - its real pin, polarity and trigger mode. The
 * pin is unmasked as the last step. */
void ioapic_route_isa(uint8_t irq, uint8_t vector, uint32_t dest);

#endif /* NYRF_APIC_H */
