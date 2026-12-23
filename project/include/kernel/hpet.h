/* High Precision Event Timer - used here only as a ruler.
 *
 * The HPET is a free-running up-counter whose period is published in its own
 * capabilities register, in femtoseconds. That makes it the one clock on the
 * machine whose rate is known without measuring anything, and so the
 * reference that the TSC and the LAPIC timer - whose rates are not published
 * - are calibrated against (research document, decision 3).
 *
 * Its comparators can raise interrupts too, but POC 2 never uses them. The
 * tick comes from the LAPIC timer, which is per-core and cheaper to reach.
 */
#ifndef NYRF_HPET_H
#define NYRF_HPET_H

#include <stdint.h>

/* Finds the HPET through ACPI, checks its period is plausible, and starts the
 * main counter. Returns 0 if there is no usable HPET, in which case
 * kernel/time/clock.c falls back to the PIT. */
int hpet_init(void);

/* The raw main counter. */
uint64_t hpet_read(void);

/* Counter ticks between two reads, correct across one wrap of a 32-bit
 * counter. */
uint64_t hpet_elapsed(uint64_t start, uint64_t end);

/* The counter's period in femtoseconds (10^-15 s), from the hardware. */
uint64_t hpet_period_fs(void);

#endif /* NYRF_HPET_H */
