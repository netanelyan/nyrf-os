/* What compat.h declares, on nyrf: memory from the kernel's heap, the
 * clock and the delays, and the socket buffer the firmware's commands are
 * built in.
 *
 * The delays never spin with interrupts closed: a short one spins with
 * them open, a long one sleeps; all of the driver runs in kernel tasks.
 * The host test (tools/test/rtw89_test.c) links this file too, against
 * its own clock and heap.
 *
 * This file is nyrf's. */

#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/timer.h>

#include "core.h"

void *rtw89_kmalloc(size_t size, int zero)
{
    /* (the parentheses: heap.h's functions, not compat.h's macros) */
    return zero ? (kzalloc)(size) : (kmalloc)(size);
}

void rtw89_kfree(const void *p)
{
    if (p)
        (kfree)((void *)p);
}

u64 rtw89_now_ns(void)
{
    return timer_now_ns();
}

u64 rtw89_now_us(void)
{
    return timer_now_ns() / 1000;
}

u32 rtw89_now_ms(void)
{
    return (u32)(timer_now_ns() / 1000000);
}

void rtw89_udelay(u32 us)
{
    const u64 until = timer_now_ns() + (u64)us * 1000;

    while (timer_now_ns() < until)
        cpu_relax();
}

void rtw89_msleep(u32 ms)
{
    /* one tick more than asked: a sleep may start just before a tick */
    sched_sleep(timer_ms_to_ticks(ms) + 1);
}

void rtw89_fsleep(u32 us)
{
    if (us < 1000)
        rtw89_udelay(us);
    else
        rtw89_msleep((us + 999) / 1000);
}

/* Linux's socket buffer, for the firmware's commands: one allocation,
 * the buffer just after the header. */
struct sk_buff *dev_alloc_skb(u32 size)
{
    struct sk_buff *skb = kzalloc(sizeof(*skb) + size + 64, GFP_KERNEL);

    if (!skb)
        return NULL;
    skb->head = (u8 *)(skb + 1);
    skb->data = skb->head;
    skb->len = 0;
    skb->size = size + 64;
    return skb;
}

void dev_kfree_skb_any(struct sk_buff *skb)
{
    kfree(skb);
}

static u8  skb_spill[4096];
static int skb_spill_logged;

/* Where Linux would stop the kernel (skb_over_panic), this logs once and
 * hands out a buffer that goes nowhere: the command is wrong, but nothing
 * is written past the end of the buffer. */
void *skb_put(struct sk_buff *skb, u32 len)
{
    u8 *tail = skb->data + skb->len;

    if (tail + len > skb->head + skb->size) {
        if (!skb_spill_logged++)
            klog("[rtw89] error: a firmware command overran its buffer (%u + %u bytes)\n", skb->len, len);
        return skb_spill;
    }
    skb->len += len;
    return tail;
}

void *skb_push(struct sk_buff *skb, u32 len)
{
    if (skb->data - len < skb->head) {
        if (!skb_spill_logged++)
            klog("[rtw89] error: a firmware command's header did not fit in front of it\n");
        return skb_spill;
    }
    skb->data -= len;
    skb->len += len;
    return skb->data;
}

void *skb_pull(struct sk_buff *skb, u32 len)
{
    if (len > skb->len)
        len = skb->len;
    skb->data += len;
    skb->len -= len;
    return skb->data;
}

void skb_reserve(struct sk_buff *skb, u32 len)
{
    if (skb->data + len <= skb->head + skb->size)
        skb->data += len;
}

void skb_trim(struct sk_buff *skb, u32 len)
{
    if (len < skb->len)
        skb->len = len;
}
