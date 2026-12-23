/* See include/kernel/stats.h. */

#include <kernel/stats.h>
#include <kernel/cpu.h>
#include <kernel/string.h>
#include <kernel/timer.h>

histogram_t stat_rt_latency;
histogram_t stat_rt_period;
histogram_t stat_input_latency;

/* Written by irq_save() and irq_restore() (cpu.h) and by sched_switch(). */
uint64_t cpu_irqoff_start;
uint64_t cpu_irqoff_max;

static uint64_t irq_max;

void hist_snapshot(histogram_t *dst, const histogram_t *src)
{
    /* About 8 KiB with interrupts closed: a few hundred nanoseconds, and only
     * when someone asks for a report. */
    const uint64_t flags = irq_save();
    memcpy(dst, src, sizeof(*dst));
    irq_restore(flags);
}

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
    /* Called with interrupts closed, from the dispatcher, so no race. */
    if (cycles > irq_max) {
        irq_max = cycles;
    }
}

void stats_reset_all(void)
{
    const uint64_t flags = irq_save();
    hist_reset(&stat_rt_latency);
    hist_reset(&stat_rt_period);
    hist_reset(&stat_input_latency);
    irq_max = 0;
    irq_restore(flags);
    timer_stats_reset();

    /* Last, and outside the section above: irq_restore() would otherwise put
     * that section's own length straight back in. */
    cpu_irqoff_max = 0;
}
