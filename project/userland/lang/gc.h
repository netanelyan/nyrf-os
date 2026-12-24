/* The heap of nyrf's interpreters: objects that are collected when nothing
 * refers to them any more, and plain memory that is not.
 *
 * Collection is mark and sweep. The marking starts from the roots the
 * interpreter names (its globals, its frames) and from every word on the C
 * stack and in the registers that could point into an object - a
 * conservative scan, so C code may hold objects in local variables across
 * any allocation without registering them anywhere. Each object found is
 * traced precisely by the interpreter's own function, which marks what that
 * object refers to; nothing reachable is ever freed, and cycles go like
 * everything else. An object's memory must therefore only be reachable
 * through other objects, the roots or the stack - never through plain
 * memory alone (build a list in a list, not in a mem_alloc'd array).
 *
 * Objects up to 4 KiB live in 64 KiB blocks of cells of one size, so the
 * scan can tell in a few instructions whether a word points into one;
 * larger ones are allocated alone and found by a binary search. Plain
 * memory has blocks of its own, which the scan never looks at. */
#ifndef LANG_GC_H
#define LANG_GC_H

#include "plat.h"

/* Every object starts with this. `state` is the collector's; the other
 * bytes are the interpreter's to use as it likes. */
typedef struct {
    uint8_t  state;
    uint8_t  tag;
    uint16_t flags;
    uint32_t extra;
} gc_hdr_t;

typedef struct {
    void (*roots)(void);         /* gc_mark every root */
    void (*trace)(void *obj);    /* gc_mark everything obj refers to */
    void (*finalize)(void *obj); /* obj is going: free its plain memory (may be NULL) */
    void (*weak)(void);          /* after marking, before sweeping: drop unmarked entries of weak tables */
    void (*oom)(void);           /* no memory even after a collection; must not return */
} gc_hooks_t;

/* stack_base: an address at the top of the C stack, the address of a local
 * in main. */
void gc_init(const gc_hooks_t *hooks, void *stack_base);

/* A new object of n bytes (its gc_hdr_t included), zeroed. */
void *gc_new(size_t n);

void gc_mark(void *obj);                      /* an object, or NULL */
void gc_scan(const void *lo, const void *hi); /* every object a word in [lo, hi) points into */
int  gc_marked(const void *obj);              /* in weak(): will it live? */
void gc_collect(void);

/* The C stack running now ends at base (a coroutine's stack, or main's
 * again); the stacks not running are scanned by whoever traces them. */
void *gc_stack_base(void);
void  gc_set_stack_base(void *base);

/* Collections can be held off while an interpreter's structures are
 * between two consistent states (nesting counts). */
void gc_pause(void);
void gc_resume(void);

size_t gc_heap_bytes(void); /* in use after the last collection, and since */
size_t gc_collections(void);

/* -- plain memory, freed by hand; its contents are not traced -- */
void *mem_alloc(size_t n); /* not zeroed */
void *mem_zalloc(size_t n);
void *mem_realloc(void *p, size_t n);
void  mem_free(void *p);

#endif /* LANG_GC_H */
