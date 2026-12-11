/* Kernel heap - allocations smaller than a page, and larger ones that do not
 * need to be physically contiguous.
 *
 * The last piece of feature 3. The PMM deals in whole 4 KiB pages; most
 * kernel objects are a few dozen bytes, and spending a page on each would
 * waste 99% of it. This layer asks the PMM for pages and cuts them up.
 *
 * Two paths, chosen by size:
 *
 *   small (up to HEAP_SMALL_MAX bytes)
 *       seven size classes, 32 to 2048 bytes. Each class has a free list and
 *       a bump pointer into its current page: a request pops the free list
 *       if it can, otherwise bumps, otherwise takes one more page from the
 *       PMM. kfree() pushes the block back on its class's list. Both are a
 *       handful of instructions - except the refill, which calls the PMM.
 *
 *   large (anything bigger)
 *       whole pages from the PMM, mapped back to back in the heap region of
 *       the address space (VMM_HEAP_BASE), followed by one unmapped guard
 *       page. Physically the pages can be anywhere; virtually the block is
 *       contiguous, which is the point of having a VMM underneath. Running
 *       off the end of a large block is a page fault, not silent corruption.
 *
 * Every block carries a 16-byte header in front of it, so the returned
 * pointer is 16-byte aligned - what System V expects of malloc - and kfree()
 * knows the size without being told.
 */
#ifndef NYRF_HEAP_H
#define NYRF_HEAP_H

#include <stddef.h>
#include <stdint.h>

/* Largest request served from a size class: the 2048-byte class minus its
 * header. */
#define HEAP_SMALL_MAX (2048 - 16)

/* Returns NULL when memory is exhausted or size is 0. Contents undefined.
 *
 * Any task may call this and kfree(), but an interrupt handler may not: it may
 * have interrupted the heap halfway through an update. */
void *kmalloc(size_t size);

/* Same, zero-filled. */
void *kzalloc(size_t size);

/* NULL is accepted and ignored. Halts on a pointer kmalloc() did not return,
 * and on a small block that is already free. */
void kfree(void *ptr);

/* Exercises both paths and checks that freeing gives every page back.
 * Halts on any mismatch. */
void heap_self_test(void);

#endif /* NYRF_HEAP_H */
