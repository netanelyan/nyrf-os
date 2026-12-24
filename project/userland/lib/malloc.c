/* malloc, free, calloc and realloc for programs.
 *
 * Two kinds of block, told apart by their header:
 *
 * Small ones - up to 2 KiB - come in fourteen sizes, each with a list of
 * the freed ones to hand out first and runs of fresh ones cut from 64 KiB
 * slabs. A program that makes a hundred thousand tokens makes the last as
 * fast as the first, and freeing one is pushing it on its list.
 *
 * Large ones lie end to end in the memory sbrk gives, each header saying
 * its size, whether it is in use and whether the one before it is - and a
 * free one also has its size in its last word, so the block after it can
 * find where it starts. A block freed is joined at once with a free
 * neighbour on either side, so memory freed in pieces comes back whole,
 * and free blocks wait in bins by size, four to each power of two, with a
 * bitmap of the bins that hold any: finding a block is a look in one bin
 * and then at the bitmap, however many there are. That is what an
 * interpreter needs, which frees hundreds of big strings at every
 * collection and asks for ones a little bigger each time.
 *
 * Memory is taken from sbrk in steps of 256 KiB at least, and a step that
 * follows on from the last grows its free end instead of starting apart. A
 * zero-sized "fence" ends every run, so nothing is ever joined across a
 * gap that something else's sbrk left. Nothing is given back to the
 * kernel: a program's heap is as big as it ever was, which is the way of
 * most mallocs, and its pages are freed when it ends. */

#include <nyrf.h>

#define ALIGN     16
#define HDR       16 /* every block's header: keeps payloads 16-byte aligned */
#define INUSE     1u
#define PREV_USED 2u
#define SMALL     4u /* a small block: the class is in the size word's upper bits */
#define FLAGS     15u

#define SMALL_MAX 2048
#define CLASSES   14
#define SLAB      65536
#define STEP      (256 * 1024)
#define MIN_LARGE 64 /* the least a free large block can be: header, two links, the footer */
#define BINS      128

typedef struct hdr {
    size_t size; /* the whole block, header included; and FLAGS */
    size_t pad;  /* keeps the header 16 bytes */
} hdr_t;

typedef struct free_large {
    hdr_t              h;
    struct free_large *next, *prev;
} free_large_t;

static const uint16_t class_size[CLASSES] = { 16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048 };
static void          *class_free[CLASSES];
static char          *slab_at, *slab_end; /* fresh small blocks are cut from here */

static free_large_t *bins[BINS];
static uint64_t      bin_map[BINS / 64];
static char         *run_end; /* the fence of the newest run, where a contiguous sbrk would join */

/* -- small blocks ------------------------------------------------------------------------ */

static int class_of(size_t n)
{
    for (int c = 0; c < CLASSES; c++) {
        if (n <= class_size[c]) {
            return c;
        }
    }
    return -1;
}

static void *large_alloc(size_t n);

static void *small_alloc(int c)
{
    void *p = class_free[c];
    if (p != NULL) {
        class_free[c] = *(void **)p;
        return p;
    }
    const size_t block = HDR + class_size[c];
    if (slab_at == NULL || (size_t)(slab_end - slab_at) < block) {
        char *s = large_alloc(SLAB - HDR);
        if (s == NULL) {
            return NULL;
        }
        slab_at  = s;
        slab_end = s + (SLAB - HDR);
    }
    hdr_t *h = (hdr_t *)slab_at;
    slab_at += block;
    h->size = (size_t)c << 8 | SMALL | INUSE;
    return h + 1;
}

/* -- large blocks ------------------------------------------------------------------------ */

static size_t bsize(const hdr_t *h)
{
    return h->size & ~(size_t)FLAGS;
}

static hdr_t *next_of(hdr_t *h)
{
    return (hdr_t *)((char *)h + bsize(h));
}

static void set_footer(hdr_t *h)
{
    *(size_t *)((char *)h + bsize(h) - sizeof(size_t)) = bsize(h);
}

/* Four bins to each power of two from 64 bytes: the bin a size falls in. */
static int bin_of(size_t size)
{
    int k = 63 - __builtin_clzll((unsigned long long)size); /* 2^k <= size */
    const int sub = (int)((size >> (k - 2)) & 3);
    const int b   = (k - 6) * 4 + sub;
    return b < 0 ? 0 : b >= BINS ? BINS - 1 : b;
}

static void bin_put(free_large_t *f)
{
    const int b = bin_of(bsize(&f->h));
    f->prev     = NULL;
    f->next     = bins[b];
    if (f->next != NULL) {
        f->next->prev = f;
    }
    bins[b] = f;
    bin_map[b / 64] |= 1ULL << (b % 64);
}

static void bin_take(free_large_t *f)
{
    const int b = bin_of(bsize(&f->h));
    if (f->prev != NULL) {
        f->prev->next = f->next;
    } else {
        bins[b] = f->next;
    }
    if (f->next != NULL) {
        f->next->prev = f->prev;
    }
    if (bins[b] == NULL) {
        bin_map[b / 64] &= ~(1ULL << (b % 64));
    }
}

/* A free block: marked, footed, the next one told, joined with any free
 * neighbour, and binned. */
static void release(hdr_t *h)
{
    size_t size = bsize(h);
    if (!(h->size & PREV_USED)) {
        const size_t before = *(size_t *)((char *)h - sizeof(size_t));
        hdr_t       *p      = (hdr_t *)((char *)h - before);
        bin_take((free_large_t *)p);
        size += bsize(p);
        h = p;
    }
    hdr_t *n = (hdr_t *)((char *)h + size);
    if (!(n->size & INUSE)) {
        bin_take((free_large_t *)n);
        size += bsize(n);
    }
    h->size = size | (h->size & PREV_USED); /* the one before is in use: it would have been joined */
    set_footer(h);
    next_of(h)->size &= ~(size_t)PREV_USED;
    bin_put((free_large_t *)h);
}

/* Memory from the kernel for at least need bytes of block: 1 if it came. */
static int grow(size_t need)
{
    /* Room for the block, a fence, and what aligning the start may cost. */
    size_t step = need + 4 * HDR > STEP ? (need + 4 * HDR + 4095) & ~(size_t)4095 : STEP;
    char  *m    = sbrk((long)step);
    if (m == NULL || (intptr_t)m < 0) { /* sbrk says no with a negative error */
        return 0;
    }
    hdr_t *block;
    if (m == run_end + HDR) {
        /* Right after the last run: its fence becomes this block's header. */
        block = (hdr_t *)run_end;
        block->size = step | (block->size & PREV_USED) | INUSE;
    } else {
        char *start = (char *)(((uintptr_t)m + ALIGN - 1) & ~(uintptr_t)(ALIGN - 1));
        step -= (size_t)(start - m);
        step &= ~(size_t)(ALIGN - 1);
        block       = (hdr_t *)start;
        block->size = (step - HDR) | PREV_USED | INUSE; /* nothing before it to join */
    }
    /* The fence: in use, size 0, so no block is joined past the run. */
    hdr_t *fence = (hdr_t *)((char *)block + bsize(block));
    fence->size  = INUSE;
    run_end      = (char *)fence;
    release(block);
    return 1;
}

/* A free block of at least size bytes, out of its bin: NULL if none. */
static free_large_t *find(size_t size)
{
    int b = bin_of(size);
    for (free_large_t *f = bins[b]; f != NULL; f = f->next) {
        if (bsize(&f->h) >= size) {
            bin_take(f);
            return f;
        }
    }
    /* Any block in a higher bin is big enough: the first such bin, by the bitmap. */
    for (int w = (b + 1) / 64; w < BINS / 64; w++) {
        uint64_t m = bin_map[w];
        if (w == (b + 1) / 64) {
            m &= ~0ULL << ((b + 1) % 64);
        }
        if (m != 0) {
            free_large_t *f = bins[w * 64 + __builtin_ctzll(m)];
            bin_take(f);
            return f;
        }
    }
    return NULL;
}

/* f, size bytes of it in use; what is left over freed again if it is
 * worth a block of its own. */
static void *use(free_large_t *f, size_t size)
{
    hdr_t       *h    = &f->h;
    const size_t have = bsize(h);
    if (have - size >= MIN_LARGE) {
        hdr_t *rest = (hdr_t *)((char *)h + size);
        rest->size  = (have - size) | PREV_USED;
        h->size     = size | (h->size & PREV_USED) | INUSE;
        release(rest);
    } else {
        h->size |= INUSE;
        next_of(h)->size |= PREV_USED;
    }
    return h + 1;
}

static size_t large_size(size_t n)
{
    const size_t size = (n + HDR + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    return size < MIN_LARGE ? MIN_LARGE : size;
}

static void *large_alloc(size_t n)
{
    if (n > ((size_t)1 << 40)) {
        return NULL;
    }
    const size_t  size = large_size(n);
    free_large_t *f    = find(size);
    if (f == NULL) {
        if (!grow(size)) {
            return NULL;
        }
        f = find(size);
        if (f == NULL) {
            return NULL;
        }
    }
    return use(f, size);
}

/* -- the C library's four ---------------------------------------------------------------- */

void *malloc(size_t n)
{
    if (n <= SMALL_MAX) {
        return small_alloc(class_of(n == 0 ? 1 : n));
    }
    return large_alloc(n);
}

void free(void *p)
{
    if (p == NULL) {
        return;
    }
    hdr_t *h = (hdr_t *)p - 1;
    if (h->size & SMALL) {
        const int c   = (int)(h->size >> 8);
        *(void **)p   = class_free[c];
        class_free[c] = p;
        return;
    }
    if (!(h->size & INUSE)) {
        write(2, "free: a block freed twice\n", 26);
        exit(134);
    }
    h->size &= ~(size_t)INUSE;
    release(h);
}

void *calloc(size_t n, size_t size)
{
    if (size != 0 && n > (size_t)-1 / size) {
        return NULL;
    }
    void *p = malloc(n * size);
    if (p != NULL) {
        memset(p, 0, n * size);
    }
    return p;
}

/* What a block holds for its owner. */
static size_t usable(const hdr_t *h)
{
    return (h->size & SMALL) ? class_size[h->size >> 8] : bsize(h) - HDR;
}

void *realloc(void *p, size_t n)
{
    if (p == NULL) {
        return malloc(n);
    }
    hdr_t       *h   = (hdr_t *)p - 1;
    const size_t has = usable(h);
    if (n <= has && (!(h->size & SMALL) || n > has / 2 || has <= 16)) {
        return p; /* fits, and not so much smaller that a small block wastes half */
    }
    if (!(h->size & SMALL) && n > SMALL_MAX) {
        /* Grow in place into a free block after it, if there is one big enough:
         * a buffer doubling as it fills never moves. */
        const size_t want = large_size(n);
        hdr_t       *next = next_of(h);
        if (!(next->size & INUSE) && bsize(h) + bsize(next) >= want) {
            bin_take((free_large_t *)next);
            h->size += bsize(next);
            next_of(h)->size |= PREV_USED;
            /* The joined block is in use: use() splits off what is spare. */
            h->size &= ~(size_t)INUSE;
            return use((free_large_t *)h, want);
        }
    }
    void *q = malloc(n);
    if (q != NULL) {
        memcpy(q, p, has < n ? has : n);
        free(p);
    }
    return q;
}
