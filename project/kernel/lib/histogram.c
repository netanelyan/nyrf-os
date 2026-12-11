/* Log-linear histogram. See include/kernel/histogram.h for the reasoning. */

#include <kernel/histogram.h>
#include <kernel/cpu.h>
#include <kernel/serial.h>
#include <kernel/string.h>

#define SUB (1u << HIST_SUB_BITS)

/* Values below 32 get a bucket each. Above that, the position of the highest
 * set bit picks the group and the five bits after it pick the bucket. */
static uint32_t bucket_of(uint64_t value)
{
    if (value < SUB) {
        return (uint32_t)value;
    }
    const uint32_t shift = 63u - (uint32_t)__builtin_clzll(value) - HIST_SUB_BITS;
    return (shift << HIST_SUB_BITS) + (uint32_t)(value >> shift);
}

/* The largest value that lands in bucket i: the inverse of bucket_of(). */
static uint64_t bucket_last(uint32_t i)
{
    if (i < SUB) {
        return i;
    }
    const uint32_t shift = (i >> HIST_SUB_BITS) - 1;
    return (((uint64_t)(i & (SUB - 1)) + SUB + 1) << shift) - 1;
}

void hist_reset(histogram_t *h)
{
    memset(h, 0, sizeof(*h));
}

void hist_record(histogram_t *h, uint64_t value)
{
    if (h->count == 0 || value < h->min) {
        h->min = value;
    }
    if (value > h->max) {
        h->max = value;
    }
    h->count++;
    h->bucket[bucket_of(value)]++;
}

uint64_t hist_percentile(const histogram_t *h, uint32_t percent)
{
    /* Rounded up: the 99th percentile of 10 samples is the 10th, not the 9th. */
    const uint64_t wanted = (h->count * percent + 99) / 100;
    uint64_t       seen   = 0;

    for (uint32_t i = 0; i < HIST_BUCKETS; i++) {
        seen += h->bucket[i];
        if (seen >= wanted && seen != 0) {
            const uint64_t last = bucket_last(i);
            return (last < h->max) ? last : h->max;
        }
    }
    return 0;
}

void hist_self_test(void)
{
    static histogram_t h;

    hist_reset(&h);
    for (uint64_t v = 1; v <= 1000; v++) {
        hist_record(&h, v);
    }

    const uint64_t median = hist_percentile(&h, 50);
    const uint64_t p99    = hist_percentile(&h, 99);

    /* Never below the true value, never more than 1/32 above it. */
    int ok = h.count == 1000 && h.min == 1 && h.max == 1000 &&
             median >= 500 && median <= 500 + 500 / 32 &&
             p99 >= 990 && p99 <= 1000;

    /* The ends of the range, where an off-by-one would write past the array. */
    ok = ok && bucket_of(0) == 0 && bucket_of(UINT64_MAX) == HIST_BUCKETS - 1 &&
         bucket_last(HIST_BUCKETS - 1) == UINT64_MAX;

    if (!ok) {
        serial_printf("[perf]  FATAL: histogram self-test: median=%u p99=%u\n", median, p99);
        cpu_halt_forever();
    }
    serial_printf("[perf]  histogram self-test passed (1..1000: median=%u p99=%u)\n", median, p99);
}
