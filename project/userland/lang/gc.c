/* The collected heap of userland/lang/gc.h.
 *
 * Memory comes from the system 2 MiB at a time and is cut into 64 KiB
 * blocks, each aligned on its size, each holding cells of one size class
 * behind a small header. Whether a word on the stack points into an object
 * is then a mask (which block), a hash lookup (is it one of ours, and does
 * it hold objects) and a division (which cell). The size classes go up in
 * steps of 16 bytes to 256, then more coarsely to 4 KiB; anything larger is
 * the C library's malloc, listed and kept sorted for the scan.
 *
 * A cell's first byte is its state: free, live, or marked during a
 * collection. A free cell links to the next free one of its class in its
 * second word. Sweeping walks every block, finalises and frees the live
 * cells that were not marked, and rebuilds the free lists as it goes, so
 * they come out in address order and allocation stays local.
 *
 * A collection starts when the bytes allocated since the last one reach
 * what was live after it (4 MiB at least): the heap grows to about twice
 * what a program keeps, and the time spent collecting stays proportional
 * to the time spent allocating. */

#include "gc.h"

#define BLOCK_SIZE  65536u
#define BLOCK_HDR   64u
#define SMALL_MAX   4096u
#define GROW_BLOCKS 32u
#ifndef GC_MIN
#define GC_MIN (4u << 20) /* a smaller one, for testing the collector hard */
#endif

enum { CELL_FREE = 0, CELL_LIVE = 1, CELL_MARKED = 2 };
enum { KIND_OBJ = 1, KIND_RAW = 2 };

typedef struct {
    uint32_t cell;   /* bytes in each cell */
    uint32_t ncells;
    uint8_t  kind;
    uint8_t  cls;
} block_t;

typedef struct {
    void *free;           /* the free cells, linked */
    char *bump, *bump_end; /* never-used cells at the end of the newest block */
    block_t *bump_block;
} pool_t;

/* -- size classes -- */
#define NCLASS 40
static uint32_t class_size[NCLASS];
static uint8_t  class_of[SMALL_MAX / 16 + 1];
static int      nclass;

static void classes_init(void)
{
    uint32_t s = 16;
    while (s <= SMALL_MAX) {
        class_size[nclass++] = s;
        s += s < 256 ? 16 : s < 1024 ? 128 : 512;
    }
    if (class_size[nclass - 1] != SMALL_MAX) {
        class_size[nclass++] = SMALL_MAX;
    }
    int c = 0;
    for (uint32_t i = 0; i <= SMALL_MAX / 16; i++) {
        while (class_size[c] < i * 16) {
            c++;
        }
        class_of[i] = (uint8_t)c;
    }
}

static pool_t obj_pool[NCLASS], raw_pool[NCLASS];

static const gc_hooks_t *hooks;
static void             *stack_base;
static int               paused, collecting;
static size_t            since, threshold = GC_MIN, live_bytes, raw_live, ncollect;

/* -- blocks: where they come from, and the set of them -- */

static char *region, *region_end;

static block_t **bset; /* open addressing on the block's address */
static size_t    bset_cap, bset_n;
static block_t **obj_blocks;
static size_t    nobj_blocks, cap_obj_blocks;

static size_t bhash(uintptr_t b)
{
    return (size_t)((b >> 16) * 0x9E3779B97F4A7C15ull >> 20);
}

static void bset_put(block_t *b)
{
    if ((bset_n + 1) * 2 > bset_cap) {
        const size_t ncap = bset_cap ? bset_cap * 2 : 1024;
        block_t    **nt   = calloc(ncap, sizeof(*nt));
        if (nt == NULL) {
            plat_write(2, "out of memory (block set)\n", 26);
            plat_exit(1);
        }
        for (size_t i = 0; i < bset_cap; i++) {
            if (bset[i] != NULL) {
                size_t j = bhash((uintptr_t)bset[i]) & (ncap - 1);
                while (nt[j] != NULL) {
                    j = (j + 1) & (ncap - 1);
                }
                nt[j] = bset[i];
            }
        }
        free(bset);
        bset     = nt;
        bset_cap = ncap;
    }
    size_t j = bhash((uintptr_t)b) & (bset_cap - 1);
    while (bset[j] != NULL) {
        j = (j + 1) & (bset_cap - 1);
    }
    bset[j] = b;
    bset_n++;
}

static block_t *bset_find(uintptr_t b)
{
    if (bset_cap == 0) {
        return NULL;
    }
    size_t j = bhash(b) & (bset_cap - 1);
    while (bset[j] != NULL) {
        if ((uintptr_t)bset[j] == b) {
            return bset[j];
        }
        j = (j + 1) & (bset_cap - 1);
    }
    return NULL;
}

static int region_grow(void)
{
#ifdef PLAT_NYRF
    /* The break, rounded up to a block, then 2 MiB of blocks. The C
     * library's malloc moves the break too, so the padding is worked out
     * from wherever it is now. */
    char           *cur = sbrk(0);
    const uintptr_t at  = ((uintptr_t)cur + BLOCK_SIZE - 1) & ~(uintptr_t)(BLOCK_SIZE - 1);
    const size_t    pad = at - (uintptr_t)cur;
    char           *p   = sbrk((long)(pad + GROW_BLOCKS * BLOCK_SIZE));
    if ((long)p < 0 || p == NULL) {
        return 0;
    }
    uintptr_t start = ((uintptr_t)p + BLOCK_SIZE - 1) & ~(uintptr_t)(BLOCK_SIZE - 1);
    uintptr_t end   = ((uintptr_t)p + pad + GROW_BLOCKS * BLOCK_SIZE) & ~(uintptr_t)(BLOCK_SIZE - 1);
    region          = (char *)start;
    region_end      = (char *)end;
#else
    char *p = aligned_alloc(BLOCK_SIZE, GROW_BLOCKS * BLOCK_SIZE);
    if (p == NULL) {
        return 0;
    }
    memset(p, 0, GROW_BLOCKS * BLOCK_SIZE);
    region     = p;
    region_end = p + GROW_BLOCKS * BLOCK_SIZE;
#endif
    return region < region_end;
}

static block_t *block_new(int kind, int cls)
{
    if (region >= region_end && !region_grow()) {
        return NULL;
    }
    block_t *b = (block_t *)region;
    region += BLOCK_SIZE;
    b->cell   = class_size[cls];
    b->ncells = (BLOCK_SIZE - BLOCK_HDR) / b->cell;
    b->kind   = (uint8_t)kind;
    b->cls    = (uint8_t)cls;
    bset_put(b);
    if (kind == KIND_OBJ) {
        if (nobj_blocks == cap_obj_blocks) {
            cap_obj_blocks = cap_obj_blocks ? cap_obj_blocks * 2 : 256;
            obj_blocks     = realloc(obj_blocks, cap_obj_blocks * sizeof(*obj_blocks));
            if (obj_blocks == NULL) {
                plat_write(2, "out of memory (blocks)\n", 23);
                plat_exit(1);
            }
        }
        obj_blocks[nobj_blocks++] = b;
    }
    return b;
}

/* A cell from pool p (class cls), or NULL if the system has no more memory. */
static void *cell_take(pool_t *p, int kind, int cls)
{
    void *c = p->free;
    if (c != NULL) {
        p->free = kind == KIND_OBJ ? ((void **)c)[1] : ((void **)c)[0];
        return c;
    }
    if (p->bump >= p->bump_end) {
        block_t *b = block_new(kind, cls);
        if (b == NULL) {
            return NULL;
        }
        p->bump       = (char *)b + BLOCK_HDR;
        p->bump_end   = p->bump + (size_t)b->ncells * b->cell;
        p->bump_block = b;
    }
    c = p->bump;
    p->bump += class_size[cls];
    return c;
}

/* -- large objects: malloc'd one by one, listed -- */

typedef struct {
    char  *p;
    size_t size;
} large_t;

static large_t *large;
static size_t   nlarge, cap_large;
static size_t   large_live;
static int      large_sorted;

/* -- the mark stack -- */

static void  **mstack;
static size_t  msp, mcap;

/* When the mark stack cannot grow - the heap is full, which is just when a
 * collection matters most - the push is dropped and remembered: after the
 * stack drains, every marked object is traced again until nothing was
 * dropped. Slower, but marking never needs memory it cannot have. */
static int mark_overflow;

static void mpush(void *o)
{
    if (msp == mcap) {
        const size_t ncap = mcap ? mcap * 2 : 65536;
        void       **n    = realloc(mstack, ncap * sizeof(*mstack));
        if (n == NULL) {
            mark_overflow = 1;
            return;
        }
        mstack = n;
        mcap   = ncap;
    }
    mstack[msp++] = o;
}

void gc_mark(void *o)
{
    if (o == NULL || ((uintptr_t)o & 7) != 0) {
        return;
    }
    gc_hdr_t *h = o;
    if (h->state == CELL_LIVE) {
        h->state = CELL_MARKED;
        mpush(o);
    }
}

int gc_marked(const void *o)
{
    return o != NULL && ((const gc_hdr_t *)o)->state == CELL_MARKED;
}

static void sort_large(void)
{
    /* Shell sort: few entries, and usually already in order. */
    for (size_t gap = nlarge / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < nlarge; i++) {
            large_t t = large[i];
            size_t  j = i;
            while (j >= gap && large[j - gap].p > t.p) {
                large[j] = large[j - gap];
                j -= gap;
            }
            large[j] = t;
        }
    }
    large_sorted = 1;
}

static void *find_object(uintptr_t w)
{
    const uintptr_t b   = w & ~(uintptr_t)(BLOCK_SIZE - 1);
    block_t        *blk = bset_find(b);
    if (blk != NULL) {
        if (blk->kind != KIND_OBJ || w < b + BLOCK_HDR) {
            return NULL;
        }
        const size_t idx = (w - b - BLOCK_HDR) / blk->cell;
        if (idx >= blk->ncells) {
            return NULL;
        }
        gc_hdr_t *h = (gc_hdr_t *)(b + BLOCK_HDR + idx * blk->cell);
        return h->state != CELL_FREE ? h : NULL;
    }
    if (nlarge == 0) {
        return NULL;
    }
    if (!large_sorted) {
        sort_large();
    }
    size_t lo = 0, hi = nlarge;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if ((uintptr_t)large[mid].p <= w) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    if ((uintptr_t)large[lo].p <= w && w < (uintptr_t)large[lo].p + large[lo].size) {
        return large[lo].p;
    }
    return NULL;
}

void gc_scan(const void *lo, const void *hi)
{
    uintptr_t a = ((uintptr_t)lo + 7) & ~(uintptr_t)7;
    for (; a + 8 <= (uintptr_t)hi; a += 8) {
        const uintptr_t w = *(const uintptr_t *)a;
        if (w < 4096) {
            continue;
        }
        gc_hdr_t *h = find_object(w);
        if (h != NULL && h->state == CELL_LIVE) {
            h->state = CELL_MARKED;
            mpush(h);
        }
    }
}

/* The registers a callee keeps are written out beside this frame, then
 * everything from here to the stack's top is scanned: whatever a caller
 * holds is in one or the other. */
static void __attribute__((noinline)) scan_c_stack(void)
{
    uint64_t regs[6];
    __asm__ __volatile__("mov %%rbx, 0(%0)\n\t"
                         "mov %%rbp, 8(%0)\n\t"
                         "mov %%r12, 16(%0)\n\t"
                         "mov %%r13, 24(%0)\n\t"
                         "mov %%r14, 32(%0)\n\t"
                         "mov %%r15, 40(%0)\n\t"
                         :
                         : "r"(regs)
                         : "memory");
    gc_scan(regs, stack_base);
}

static void drain(void)
{
    while (msp > 0) {
        void *o = mstack[--msp];
        hooks->trace(o);
    }
}

static void retrace_marked(void)
{
    while (mark_overflow) {
        mark_overflow = 0;
        for (size_t bi = 0; bi < nobj_blocks; bi++) {
            block_t     *b    = obj_blocks[bi];
            pool_t      *p    = &obj_pool[b->cls];
            char        *cell = (char *)b + BLOCK_HDR;
            const size_t sz   = b->cell;
            char        *end  = p->bump_block == b ? p->bump : cell + (size_t)b->ncells * sz;
            for (char *c = cell; c < end; c += sz) {
                if (((gc_hdr_t *)c)->state == CELL_MARKED) {
                    hooks->trace(c);
                    drain();
                }
            }
        }
        for (size_t i = 0; i < nlarge; i++) {
            if (((gc_hdr_t *)large[i].p)->state == CELL_MARKED) {
                hooks->trace(large[i].p);
                drain();
            }
        }
    }
}

static void sweep(void)
{
    for (int c = 0; c < nclass; c++) {
        obj_pool[c].free = NULL;
    }
    live_bytes = 0;
    /* Backwards, so each free list comes out in address order. */
    for (size_t bi = nobj_blocks; bi-- > 0;) {
        block_t     *b    = obj_blocks[bi];
        pool_t      *p    = &obj_pool[b->cls];
        char        *cell = (char *)b + BLOCK_HDR;
        const size_t sz   = b->cell;
        char        *end  = p->bump_block == b ? p->bump : cell + (size_t)b->ncells * sz;
        for (char *c = end - sz; c >= cell; c -= sz) {
            gc_hdr_t *h = (gc_hdr_t *)c;
            if (h->state == CELL_MARKED) {
                h->state = CELL_LIVE;
                live_bytes += sz;
                continue;
            }
            if (h->state == CELL_LIVE && hooks->finalize != NULL) {
                hooks->finalize(h);
            }
            h->state        = CELL_FREE;
            ((void **)c)[1] = p->free;
            p->free         = c;
        }
    }
    size_t k   = 0;
    large_live = 0;
    for (size_t i = 0; i < nlarge; i++) {
        gc_hdr_t *h = (gc_hdr_t *)large[i].p;
        if (h->state == CELL_MARKED) {
            h->state = CELL_LIVE;
            large_live += large[i].size;
            large[k++] = large[i];
        } else {
            if (hooks->finalize != NULL) {
                hooks->finalize(h);
            }
            free(large[i].p);
        }
    }
    nlarge = k;
}

void gc_collect(void)
{
    if (collecting || hooks == NULL) {
        return;
    }
    collecting = 1;
    sort_large();
    if (hooks->roots != NULL) {
        hooks->roots();
    }
    drain();
    scan_c_stack();
    drain();
    retrace_marked();
    if (hooks->weak != NULL) {
        hooks->weak();
    }
    sweep();
    const size_t live = live_bytes + large_live + raw_live;
    threshold         = live > GC_MIN ? live : GC_MIN;
    since             = 0;
    ncollect++;
    collecting = 0;
}

void gc_init(const gc_hooks_t *h, void *base)
{
    if (nclass == 0) {
        classes_init();
    }
    hooks      = h;
    stack_base = base;
    gc_reserve();
}

void *gc_stack_base(void) { return stack_base; }
void  gc_set_stack_base(void *base) { stack_base = base; }
void  gc_pause(void) { paused++; }
void  gc_resume(void) { paused--; }
size_t gc_heap_bytes(void) { return live_bytes + large_live + raw_live + since; }
size_t gc_collections(void) { return ncollect; }

/* -- running out --
 *
 * At start a reserve of blocks is set aside. When the system has no more
 * memory, a collection has not found enough, and an allocation of an
 * object or of small plain memory cannot be met, the reserve is given out
 * and the interpreter told (hooks->oom): it can stop the computation at the
 * next safe point (Python raises MemoryError) or jump out at once (Lua).
 * The large allocations that fail - a list of a billion items - are what
 * the gc_try and mem_try functions answer NULL for instead, so the caller
 * can raise its error on the spot. */

static char *reserve_lo, *reserve_hi;

int gc_reserve(void)
{
    if (reserve_lo != NULL) {
        return 1;
    }
    char *r = region, *re = region_end;
    if (!region_grow()) {
        region = r, region_end = re;
        return 0;
    }
    reserve_lo = region, reserve_hi = region_end;
    region = r, region_end = re;
    return 1;
}

static int use_reserve(void)
{
    if (reserve_lo == NULL) {
        return 0;
    }
    region     = reserve_lo;
    region_end = reserve_hi;
    reserve_lo = reserve_hi = NULL;
    if (hooks != NULL && hooks->oom != NULL) {
        hooks->oom();
    }
    return 1;
}

static void out_of_memory(void)
{
    if (hooks != NULL && hooks->oom != NULL) {
        hooks->oom();
    }
    plat_write(2, "out of memory\n", 14);
    plat_exit(1);
}

/* A cell of class cls from pool, collecting and then using the reserve if need be. */
static void *cell_get(pool_t *pool, int kind, int cls)
{
    void *c = cell_take(pool, kind, cls);
    if (c == NULL) {
        if (!paused) {
            gc_collect();
        }
        c = cell_take(pool, kind, cls);
        if (c == NULL && use_reserve()) {
            c = cell_take(pool, kind, cls);
        }
        if (c == NULL) {
            out_of_memory();
        }
    }
    return c;
}

/* malloc, with a collection before giving up; NULL then if try_, else the end. */
static void *sys_alloc(size_t n, int try_)
{
    void *p = malloc(n);
    if (p == NULL && !paused) {
        gc_collect();
        p = malloc(n);
    }
    if (p == NULL && !try_) {
        out_of_memory();
    }
    return p;
}

/* A large size rounded up to one of eight steps per power of two: a block
 * freed by one string or list can be had again by the next of nearly its
 * size, which is how such things grow. */
static size_t large_round(size_t n)
{
    size_t step = (size_t)1 << (63 - __builtin_clzll(n) - 3);
    return (n + step - 1) & ~(step - 1);
}

/* zero: how much of it to clear - all of it, or just the header of an
 * object whose tail its maker writes at once (a string's bytes). */
static void *large_new(size_t n, int try_, size_t zero)
{
    if (nlarge == cap_large) {
        const size_t ncap = cap_large ? cap_large * 2 : 64;
        large_t     *nl   = realloc(large, ncap * sizeof(*nl));
        if (nl == NULL) {
            out_of_memory();
        }
        large     = nl;
        cap_large = ncap;
    }
    n       = large_round(n);
    char *p = sys_alloc(n, try_);
    if (p == NULL) {
        return NULL;
    }
    plat_zero(p, zero < n ? zero : n);
    ((gc_hdr_t *)p)->state = CELL_LIVE;
    if (nlarge > 0 && large[nlarge - 1].p > p) {
        large_sorted = 0;
    }
    large[nlarge].p      = p;
    large[nlarge++].size = n;
    since += n;
    return p;
}

static void *obj_new(size_t n, int try_, size_t zero)
{
    if (since >= threshold && !paused) {
        gc_collect();
    }
    if (n > SMALL_MAX) {
        return large_new(n, try_, zero);
    }
    const int cls = class_of[(n + 15) >> 4];
    void     *c   = cell_get(&obj_pool[cls], KIND_OBJ, cls);
    plat_zero(c, class_size[cls]);
    ((gc_hdr_t *)c)->state = CELL_LIVE;
    since += class_size[cls];
    return c;
}

void *gc_new(size_t n) { return obj_new(n, 0, n); }
void *gc_try_new(size_t n) { return obj_new(n, 1, n); }
void *gc_try_new_data(size_t n, size_t header) { return obj_new(n, 1, header); }

/* -- plain memory -- */

typedef struct {
    size_t size;
    size_t pad;
} raw_large_t;

static void *raw_new(size_t n, int try_)
{
    if (since >= threshold && !paused) {
        gc_collect();
    }
    if (n <= SMALL_MAX) {
        const int cls = class_of[(n + 15) >> 4];
        void     *c   = cell_get(&raw_pool[cls], KIND_RAW, cls);
        since += class_size[cls];
        raw_live += class_size[cls];
        return c;
    }
    n              = large_round(n);
    raw_large_t *r = sys_alloc(sizeof(raw_large_t) + n, try_);
    if (r == NULL) {
        return NULL;
    }
    r->size = n;
    since += n;
    raw_live += n;
    return r + 1;
}

void *mem_alloc(size_t n) { return raw_new(n, 0); }
void *mem_try_alloc(size_t n) { return raw_new(n, 1); }

void *mem_zalloc(size_t n)
{
    void *p = mem_alloc(n);
    plat_zero(p, n);
    return p;
}

void mem_free(void *p)
{
    if (p == NULL) {
        return;
    }
    block_t *b = bset_find((uintptr_t)p & ~(uintptr_t)(BLOCK_SIZE - 1));
    if (b != NULL) {
        pool_t *pool    = &raw_pool[b->cls];
        ((void **)p)[0] = pool->free;
        pool->free      = p;
        raw_live -= b->cell;
        return;
    }
    raw_large_t *r = (raw_large_t *)p - 1;
    raw_live -= r->size;
    free(r);
}

static void *raw_resize(void *p, size_t n, int try_)
{
    if (p == NULL) {
        return raw_new(n, try_);
    }
    block_t *b = bset_find((uintptr_t)p & ~(uintptr_t)(BLOCK_SIZE - 1));
    size_t   old;
    if (b != NULL) {
        old = b->cell;
        if (n <= old) {
            return p;
        }
    } else {
        raw_large_t *r = (raw_large_t *)p - 1;
        old            = r->size;
        if (n <= old) {
            return p;
        }
        if (n > SMALL_MAX) {
            n               = large_round(n);
            raw_large_t *nr = realloc(r, sizeof(raw_large_t) + n);
            if (nr == NULL && !paused) {
                gc_collect();
                nr = realloc(r, sizeof(raw_large_t) + n);
            }
            if (nr == NULL) {
                if (try_) {
                    return NULL;
                }
                out_of_memory();
            }
            raw_live = raw_live - old + n;
            since += n > old ? n - old : 0;
            nr->size = n;
            return nr + 1;
        }
    }
    void *q = raw_new(n, try_);
    if (q == NULL) {
        return NULL;
    }
    plat_copy(q, p, old < n ? old : n);
    mem_free(p);
    return q;
}

void *mem_realloc(void *p, size_t n) { return raw_resize(p, n, 0); }
void *mem_try_realloc(void *p, size_t n) { return raw_resize(p, n, 1); }

