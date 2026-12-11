/* Kernel heap - size classes for small blocks, mapped pages for large ones.
 * See include/kernel/heap.h for the design. */

#include <kernel/heap.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/cpu.h>
#include <kernel/string.h>
#include <kernel/sched.h>
#include <kernel/serial.h>

/* Written into every header, and changed on free. A pointer that kmalloc()
 * never returned is very unlikely to have one of these 16 bytes in front of
 * it, and a block freed twice has the FREE value the second time. */
#define MAGIC_SMALL 0x6B6D616C /* "lamk" */
#define MAGIC_LARGE 0x6B6D4C47 /* "GLmk" */
#define MAGIC_FREE  0x65657266 /* "free" */

/* 16 bytes, so that what follows it is as aligned as the header. For a small
 * block 'size' is the class index; for a large one, the page count. 'next'
 * links free small blocks and is unused otherwise. */
typedef struct block {
    uint32_t      magic;
    uint32_t      size;
    struct block *next;
} block_t;

_Static_assert(sizeof(block_t) == 16, "the block header must keep payloads 16-byte aligned");

#define CLASSES     7
#define CLASS_MIN   32  /* class n holds blocks of CLASS_MIN << n bytes */

typedef struct {
    block_t *free_list;
    uint8_t *bump;      /* next unused byte in the current page           */
    uint8_t *bump_end;  /* end of the current page                        */
    uint64_t pages;     /* pages this class has taken from the PMM        */
} size_class_t;

static size_class_t classes[CLASSES];

/* Where the next large block goes. Only ever moves up: freed ranges are not
 * reused. The region is 64 TiB, so at this kernel's scale it does not run
 * out - but it is the thing to revisit when the heap sees long-running
 * churn. */
static uint64_t large_next = VMM_HEAP_BASE;

static void heap_fatal(const char *why, uint64_t value)
{
    serial_printf("[heap]  FATAL: %s (%x)\n", why, value);
    cpu_halt_forever();
}

/* The smallest class whose blocks fit size bytes plus the header. */
static int class_for(size_t size)
{
    const size_t need = size + sizeof(block_t);
    int          c    = 0;

    while (c < CLASSES && (size_t)(CLASS_MIN << c) < need) {
        c++;
    }
    return c; /* == CLASSES means "not a small request" */
}

static void *small_alloc(int c)
{
    size_class_t *sc = &classes[c];
    const size_t  bs = (size_t)CLASS_MIN << c;
    block_t      *b;

    if (sc->free_list != NULL) {
        b             = sc->free_list;
        sc->free_list = b->next;
    } else {
        if (sc->bump == sc->bump_end) {
            /* The bump runs one page at a time. Class sizes are powers of two
             * no larger than half a page, so a page divides evenly and the
             * pointer always lands exactly on bump_end. */
            const uint64_t page = pmm_alloc_page();
            if (page == 0) {
                return NULL;
            }
            sc->bump     = (uint8_t *)phys_to_virt(page);
            sc->bump_end = sc->bump + PMM_PAGE_SIZE;
            sc->pages++;
        }
        b         = (block_t *)sc->bump;
        sc->bump += bs;
    }

    b->magic = MAGIC_SMALL;
    b->size  = (uint32_t)c;
    b->next  = NULL;
    return b + 1;
}

static void *large_alloc(size_t size)
{
    const uint64_t pages = (size + sizeof(block_t) + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    const uint64_t base  = large_next;

    for (uint64_t i = 0; i < pages; i++) {
        const uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            /* Give back what was already taken, so a failed request leaks
             * nothing. */
            for (uint64_t j = 0; j < i; j++) {
                const uint64_t v = base + j * PMM_PAGE_SIZE;
                const uint64_t p = vmm_translate(v);
                vmm_unmap_page(v);
                pmm_free_page(p);
            }
            return NULL;
        }
        vmm_map_page(base + i * PMM_PAGE_SIZE, phys, VMM_WRITE);
    }

    /* +1: the guard page after the block stays unmapped. */
    large_next += (pages + 1) * PMM_PAGE_SIZE;

    block_t *b = (block_t *)(uintptr_t)base;
    b->magic   = MAGIC_LARGE;
    b->size    = (uint32_t)pages;
    b->next    = NULL;
    return b + 1;
}

void *kmalloc(size_t size)
{
    if (size == 0) {
        return NULL;
    }
    const int c = class_for(size);

    /* One task at a time: another one entering halfway through a list update
     * would be handed the same block. */
    sched_preempt_disable();
    void *p = (c < CLASSES) ? small_alloc(c) : large_alloc(size);
    sched_preempt_enable();
    return p;
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p != NULL) {
        memset(p, 0, size);
    }
    return p;
}

static void free_block(void *ptr)
{
    block_t *b = (block_t *)ptr - 1;

    if (b->magic == MAGIC_SMALL && b->size < CLASSES) {
        b->magic                = MAGIC_FREE;
        b->next                 = classes[b->size].free_list;
        classes[b->size].free_list = b;
        return;
    }

    if (b->magic == MAGIC_LARGE) {
        const uint64_t base  = (uint64_t)(uintptr_t)b;
        const uint64_t pages = b->size;

        /* The header is inside the first page, so it is marked before that
         * page goes away - a second kfree() then faults on the unmapped
         * header instead of freeing someone else's pages. */
        b->magic = MAGIC_FREE;
        for (uint64_t i = 0; i < pages; i++) {
            const uint64_t v = base + i * PMM_PAGE_SIZE;
            const uint64_t p = vmm_translate(v);
            vmm_unmap_page(v);
            pmm_free_page(p);
        }
        return;
    }

    heap_fatal(b->magic == MAGIC_FREE ? "double free" : "kfree of a pointer kmalloc did not return",
               (uint64_t)(uintptr_t)ptr);
}

void kfree(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    sched_preempt_disable();
    free_block(ptr);
    sched_preempt_enable();
}

void heap_self_test(void)
{
    const uint64_t free_before = pmm_free_count();

    /* One block from every class, each filled with its own index. Allocating
     * all of them before checking any proves the blocks do not overlap. */
    void *small[CLASSES];
    for (int c = 0; c < CLASSES; c++) {
        const size_t size = ((size_t)CLASS_MIN << c) - sizeof(block_t);
        small[c] = kmalloc(size);
        if (small[c] == NULL || ((uintptr_t)small[c] & 15) != 0) {
            heap_fatal("self-test: small block missing or misaligned", (uint64_t)c);
        }
        memset(small[c], c + 1, size);
    }
    for (int c = 0; c < CLASSES; c++) {
        const size_t   size = ((size_t)CLASS_MIN << c) - sizeof(block_t);
        const uint8_t *p    = small[c];
        if (p[0] != c + 1 || p[size - 1] != c + 1) {
            heap_fatal("self-test: small blocks overlap", (uint64_t)c);
        }
    }

    /* A freed block is the next one handed out of its class: the free list
     * is LIFO, and this is what makes the common case O(1). */
    void *again = small[2];
    kfree(small[2]);
    small[2] = kmalloc(100);
    if (small[2] != again) {
        heap_fatal("self-test: freed block was not reused", (uint64_t)(uintptr_t)small[2]);
    }

    /* A large block, three pages - with its first and last byte written, so
     * both ends are proven mapped. */
    const size_t big_size = 3 * PMM_PAGE_SIZE - sizeof(block_t);
    uint8_t     *big      = kmalloc(big_size);
    if (big == NULL || (uint64_t)(uintptr_t)big < VMM_HEAP_BASE) {
        heap_fatal("self-test: large block not in the heap region", (uint64_t)(uintptr_t)big);
    }
    big[0]            = 0xAB;
    big[big_size - 1] = 0xCD;
    if (big[0] != 0xAB || big[big_size - 1] != 0xCD) {
        heap_fatal("self-test: large block did not hold its pattern", (uint64_t)(uintptr_t)big);
    }
    const uint64_t big_base = (uint64_t)(uintptr_t)big - sizeof(block_t);
    if (vmm_translate(big_base + 3 * PMM_PAGE_SIZE) != 0) {
        heap_fatal("self-test: guard page is mapped", big_base + 3 * PMM_PAGE_SIZE);
    }

    serial_printf("[heap]  self-test: small %x .. %x, large %x (3 pages + guard)\n",
                  (uint64_t)(uintptr_t)small[0], (uint64_t)(uintptr_t)small[CLASSES - 1],
                  (uint64_t)(uintptr_t)big);

    kfree(big);
    for (int c = 0; c < CLASSES; c++) {
        kfree(small[c]);
    }

    /* Large blocks return their pages immediately. Small classes keep theirs
     * - that is what makes the next allocation cheap - so the count comes
     * back to the starting point minus exactly the pages the classes hold,
     * plus any page table the large block's mapping needed. */
    uint64_t class_pages = 0;
    for (int c = 0; c < CLASSES; c++) {
        class_pages += classes[c].pages;
    }
    const uint64_t free_after = pmm_free_count();
    if (free_after + class_pages > free_before || free_before - free_after - class_pages > 3) {
        heap_fatal("self-test: pages leaked", free_before - free_after);
    }

    serial_printf("[heap]  self-test passed (%u pages held by size classes)\n", class_pages);
}
