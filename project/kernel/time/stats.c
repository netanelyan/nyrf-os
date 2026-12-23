/* Latency histograms. See include/kernel/stats.h. */

#include <kernel/stats.h>
#include <kernel/cpu.h>

histogram_t stat_tick_error;
histogram_t stat_tick_isr;
histogram_t stat_rt_latency;
histogram_t stat_rt_period;
histogram_t stat_input_latency;

/* Declared in cpu.h, where irq_save() and irq_restore() update them inline. */
uint64_t cpu_irqoff_start;
uint64_t cpu_irqoff_max;

static uint64_t irq_max;

uint64_t stats_irqoff_max(void)
{
    return cpu_irqoff_max;
}

uint64_t stats_irq_max(void)
{
    return irq_max;
}

void stats_note_irq(uint64_t cycles)
{
    /* Interrupt context: interrupts are already off. */
    if (cycles > irq_max) {
        irq_max = cycles;
    }
}

/* Bucket index for a value.
 *
 * Below 8 the value is its own bucket. Above, the position of the top set bit
 * (bsr, one instruction) picks the power of two, and the three bits just
 * under it pick one of eight sub-buckets inside it:
 *
 *   value 8..15     msb 3   buckets  8..15  (width 1)
 *   value 16..31    msb 4   buckets 16..23  (width 2)
 *   value 32..63    msb 5   buckets 24..31  (width 4)
 *   ...
 *
 * so the indices run on contiguously from the exact range. */
static inline unsigned hist_index(uint64_t v)
{
    if (v < HIST_SUB) {
        return (unsigned)v;
    }
    const unsigned msb = 63u - (unsigned)__builtin_clzll(v);
    return (msb - HIST_SUB_BITS + 1) * HIST_SUB +
           (unsigned)((v >> (msb - HIST_SUB_BITS)) & (HIST_SUB - 1));
}

/* The largest value that lands in bucket i - the inverse of the above. */
static uint64_t hist_upper_edge(unsigned i)
{
    if (i < HIST_SUB) {
        return i;
    }
    const unsigned octave = i / HIST_SUB;       /* 1 for buckets 8..15 */
    const unsigned sub    = i % HIST_SUB;
    const unsigned shift  = octave - 1;
    if (shift >= 60) {
        return ~0ULL; /* the top octave's edges do not fit in 64 bits */
    }
    const uint64_t lower  = (uint64_t)(HIST_SUB + sub) << shift;
    return lower + ((1ULL << shift) - 1);
}

void hist_record(histogram_t *h, uint64_t value)
{
    const uint64_t flags = irq_save();

    if (h->count == 0 || value < h->min) {
        h->min = value;
    }
    if (value > h->max) {
        h->max = value;
    }
    h->count++;
    h->sum += value;
    h->bucket[hist_index(value)]++;

    irq_restore(flags);
}

void hist_reset(histogram_t *h)
{
    const uint64_t flags = irq_save();
    __builtin_memset(h, 0, sizeof(*h));
    irq_restore(flags);
}

void hist_snapshot(histogram_t *dst, const histogram_t *src)
{
    const uint64_t flags = irq_save();
    __builtin_memcpy(dst, src, sizeof(*dst));
    irq_restore(flags);
}

uint64_t hist_percentile(const histogram_t *h, unsigned permille)
{
    if (h->count == 0) {
        return 0;
    }

    /* The rank of the sample we want, rounded up: p99 of 150 samples is the
     * 149th smallest, not the 148th. */
    const uint64_t rank = (h->count * permille + 999) / 1000;
    uint64_t       seen = 0;

    for (unsigned i = 0; i < HIST_BUCKETS; i++) {
        seen += h->bucket[i];
        if (seen >= rank && seen != 0) {
            const uint64_t edge = hist_upper_edge(i);
            return edge < h->max ? edge : h->max;
        }
    }
    return h->max;
}

void stats_reset_all(void)
{
    hist_reset(&stat_tick_error);
    hist_reset(&stat_tick_isr);
    hist_reset(&stat_rt_latency);
    hist_reset(&stat_rt_period);
    hist_reset(&stat_input_latency);

    const uint64_t flags = irq_save();
    irq_max = 0;
    irq_restore(flags);
    /* Cleared after the restore above, which would otherwise record its own
     * few cycles as the new maximum straight away. Harmless either way. */
    cpu_irqoff_max = 0;
}
