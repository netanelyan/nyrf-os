/* The 8254 Programmable Interval Timer - the calibration fallback.
 *
 * Present on every PC since the original one, and its input clock is fixed at
 * 1.193182 MHz by that same history, so like the HPET it is a clock of known
 * rate. It is slow to read and coarse, which is why it is only the fallback
 * (research document, decision 3): kernel/time/clock.c uses it when the
 * firmware publishes no HPET.
 *
 * Only channel 2 is touched. Its gate is software-controlled through port
 * 0x61 and its output can be read back there, so a one-shot countdown can be
 * timed by polling, with no interrupt at all. Channel 0, which would need
 * IRQ 0, is left alone.
 */
#ifndef NYRF_PIT_H
#define NYRF_PIT_H

#include <stdint.h>

#define PIT_HZ 1193182ULL

/* Starts channel 2 counting down from `count` (mode 0, one-shot). The longest
 * possible wait is 65535 counts, about 55 ms. */
void pit_oneshot_start(uint16_t count);

/* Nonzero once the countdown has reached zero. */
int pit_oneshot_done(void);

#endif /* NYRF_PIT_H */
