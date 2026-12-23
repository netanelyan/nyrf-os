/* HPET - the High Precision Event Timer, used here as a ruler.
 *
 * The kernel has two faster clocks, the TSC and the Local APIC timer, and
 * neither says how fast it runs: the frequency depends on the CPU model and is
 * not reported reliably. The HPET is the opposite. It is slow to read, but it
 * states its own period in a register. So it is read for a fraction of a
 * second at boot to learn the speed of the other two, and then left alone.
 *
 * It can raise interrupts as well. This kernel does not use that: the Local
 * APIC timer is inside the CPU and needs no trip over the bus.
 */
#ifndef NYRF_HPET_H
#define NYRF_HPET_H

#include <stdint.h>

/* Finds the HPET through ACPI, maps it uncached and starts its counter.
 * Requires acpi_init(). Returns 0, or -1 if the machine has none or reports an
 * impossible period. */
int hpet_init(void);

/* The low 32 bits of the counter. Some HPETs only have 32, and reading all 64
 * of one that does takes two bus accesses on some implementations, which can
 * tear. 32 bits wrap after 43 seconds at 100 MHz, far longer than anything
 * measured here. */
uint32_t hpet_read(void);

/* Nanoseconds since an earlier hpet_read(). Correct across one wrap, because
 * the subtraction is unsigned and 32 bits wide. */
uint64_t hpet_elapsed_ns(uint32_t start);

/* Whether hpet_init() found one. Without it the timer calibrates against
 * the PIT instead. */
int hpet_present(void);

/* Femtoseconds per count. */
uint64_t hpet_period_fs(void);

/* The whole counter, for stretches longer than 43 seconds - bench checks
 * the calibration over minutes. Safe against the tear between the halves.
 * On a 32-bit HPET it is those 32 bits, and wraps as they do. */
uint64_t hpet_read64(void);

#endif /* NYRF_HPET_H */
