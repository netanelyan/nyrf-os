/* The IO APIC: where device interrupt lines become vectors on a CPU.
 *
 * The local APIC (lapic.h) is the CPU's own end of interrupt delivery; the IO
 * APIC is the other end, the board's. Each of its pins is one interrupt line,
 * and each pin has a redirection entry saying which vector to raise on which
 * CPU, and how the line signals - edge or level, active high or low.
 *
 * The sixteen legacy ISA lines (keyboard on 1, COM1 on 4, the mouse on 12)
 * arrive on pins that usually match their numbers, but not always: the MADT
 * lists overrides, IRQ 0 on GSI 2 being the classic one. ioapic_route_isa()
 * applies them, so a driver only names the ISA IRQ it knows.
 */
#ifndef NYRF_IOAPIC_H
#define NYRF_IOAPIC_H

#include <stdint.h>

/* Maps the first IO APIC the MADT lists and masks every pin. Requires
 * acpi_init(). Without an IO APIC, routing does nothing and says so. */
void ioapic_init(void);

/* Routes ISA IRQ irq to vector on the local APIC with ID dest, honouring the
 * MADT's override for that IRQ, and unmasks it. */
void ioapic_route_isa(uint8_t irq, uint8_t vector, uint32_t dest);

#endif /* NYRF_IOAPIC_H */
