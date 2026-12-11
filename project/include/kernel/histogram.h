/* Histogram - how the kernel remembers a million measurements in 8 KiB.
 *
 * An average hides exactly what this project is about: one late tick in a
 * thousand disappears in it. Keeping every sample would show it, but writing a
 * growing log from an interrupt handler disturbs the thing being measured. A
 * histogram is the way between: recording a sample is one increment, always
 * the same cost, and the median and the 99th percentile can still be read out
 * afterwards.
 *
 * The buckets are not equally wide. Each power of two is split into 32, so a
 * bucket is never wider than 1/32 of the value in it. That covers everything
 * from one cycle to hours with the same relative error, about 3%, where equal
 * buckets would need to know the range in advance. Minimum and maximum are
 * kept exactly, because the maximum is the number that decides whether a
 * frame is missed.
 */
#ifndef NYRF_HISTOGRAM_H
#define NYRF_HISTOGRAM_H

#include <stdint.h>

#define HIST_SUB_BITS 5
#define HIST_BUCKETS  ((64 - HIST_SUB_BITS + 1) << HIST_SUB_BITS)

/* All zero is an empty histogram, so one in .bss needs no initialisation. */
typedef struct {
    uint64_t count;
    uint64_t min;
    uint64_t max;
    uint32_t bucket[HIST_BUCKETS];
} histogram_t;

void hist_reset(histogram_t *h);

/* Constant time and no allocation: safe in an interrupt handler. */
void hist_record(histogram_t *h, uint64_t value);

/* The value that percent % of the samples do not exceed. Rounded up to the end
 * of its bucket, so it may overstate by 3% but never understates. 0 if the
 * histogram is empty. */
uint64_t hist_percentile(const histogram_t *h, uint32_t percent);

/* Records 1..1000 and checks the answers, which are known. Halts on a
 * mismatch: a measurement tool that is wrong is worse than none. */
void hist_self_test(void);

#endif /* NYRF_HISTOGRAM_H */
