/* The engine's memory: a heap per realm, a mark-and-sweep collector, and
 * strings. See include/kernel/js.h.
 *
 * The heap takes blocks of 256 KiB from the host and cuts them into twenty
 * size classes, 16 bytes to 2 KiB, each with a free list; anything larger
 * is a block of its own with a header that links it into a list. Nothing
 * is ever handed back to the host before the realm ends - js_rt_free()
 * walks the two lists and frees them whole - so a page's scripts cannot
 * leak past the page, and freeing a block costs a push onto a list. The
 * caller says how big the block it frees is, which saves every block a
 * header.
 *
 * Every cell the collector knows - strings, symbols, objects, compiled
 * functions, boxes - starts with a gc_hdr linking it into one list. The
 * collector only runs at a safe point: an instruction boundary in the
 * interpreter, where everything live is in a frame's slots or stack, in an
 * object, or rooted. Allocating never collects; it only says a collection
 * is due. So C code that makes a few objects and returns needs no care at
 * all; only a native that calls back into JavaScript (which reaches safe
 * points) while holding a value nothing else references must root it, with
 * js_push_tmp(). Marking is iterative, from a gray stack; if the stack
 * fills, the cells left over are marked 2 and found again by a walk of the
 * list, so marking never recurses and never fails.
 *
 * Out of memory. Past the realm's limit a collection is asked for, and if
 * the heap is still too full after it the running script is stopped, like a
 * runaway one. If the host itself has no memory, there is nothing sensible
 * a half-done allocation can return: the engine jumps back to where the
 * host called it, and the realm is dead from then on - it can only be
 * freed, which still works, because the lists are only changed once an
 * allocation has succeeded. */

#include "js_int.h"

/* -- jumping out ------------------------------------------------------------------------------------ */

#if !defined(_WIN32)
__asm__(".text\n"
        ".globl js_setjmp\n"
        "js_setjmp:\n"
        "  mov %rbx, 0(%rdi)\n"
        "  mov %rbp, 8(%rdi)\n"
        "  mov %r12, 16(%rdi)\n"
        "  mov %r13, 24(%rdi)\n"
        "  mov %r14, 32(%rdi)\n"
        "  mov %r15, 40(%rdi)\n"
        "  lea 8(%rsp), %rdx\n"
        "  mov %rdx, 48(%rdi)\n"
        "  mov (%rsp), %rdx\n"
        "  mov %rdx, 56(%rdi)\n"
        "  xor %eax, %eax\n"
        "  ret\n"
        ".globl js_longjmp\n"
        "js_longjmp:\n"
        "  mov 0(%rdi), %rbx\n"
        "  mov 8(%rdi), %rbp\n"
        "  mov 16(%rdi), %r12\n"
        "  mov 24(%rdi), %r13\n"
        "  mov 32(%rdi), %r14\n"
        "  mov 40(%rdi), %r15\n"
        "  mov 48(%rdi), %rsp\n"
        "  mov $1, %eax\n"
        "  jmp *56(%rdi)\n");
#endif

void js_oom(js_rt *rt)
{
    rt->dead = 1;
    if (rt->jmp != NULL) {
        js_longjmp((js_jmpbuf *)rt->jmp);
    }
    /* No entry point is active: there is no way to go on. */
    for (;;) {
    }
}

/* -- the heap -------------------------------------------------------------------------------------- */

#define CHUNK     (256 * 1024)
#define SMALL_MAX 2048

static const uint16_t class_size[JS_CLASSES] = { 16,  32,  48,  64,  80,  96,  112,  128,  160,  192,
                                                 224, 256, 320, 384, 448, 512, 768, 1024, 1536, 2048 };
static uint8_t class_for[SMALL_MAX / 16 + 1];
static int     classes_ready;

static void classes_init(void)
{
    int c = 0;
    for (int i = 0; i <= SMALL_MAX / 16; i++) {
        while (class_size[c] < i * 16) {
            c++;
        }
        class_for[i] = (uint8_t)c;
    }
    classes_ready = 1;
}

static inline int class_of(size_t n)
{
    return class_for[(n + 15) / 16];
}

typedef struct big {
    struct big *next, *prev;
    size_t      size;
    size_t      pad;
} big_t;

typedef struct chunk {
    struct chunk *next;
    size_t        pad;
} chunk_t;

static void account(js_rt *rt, size_t n)
{
    rt->used += n;
    rt->since_gc += n;
    if (rt->since_gc > rt->threshold || rt->used > rt->limit) {
        rt->gc_pending = 1;
    }
}

void *js_malloc(js_rt *rt, size_t n)
{
    if (n == 0) {
        n = 1;
    }
    if (n <= SMALL_MAX) {
        const int c  = class_of(n);
        void     *p  = rt->free_list[c];
        const size_t cs = class_size[c];
        if (p != NULL) {
            rt->free_list[c] = *(void **)p;
        } else {
            if (rt->bump + cs > rt->bump_end) {
                chunk_t *k = rt->host.alloc(CHUNK);
                if (k == NULL) {
                    js_oom(rt);
                }
                k->next    = rt->chunks;
                rt->chunks = k;
                rt->bump   = (char *)(k + 1);
                rt->bump_end = (char *)k + CHUNK;
            }
            p = rt->bump;
            rt->bump += cs;
        }
        account(rt, cs);
        return p;
    }
    /* A large block: refused past the limit, which a single huge string or
     * array would otherwise blow through in one go. */
    if (n > ((size_t)16 << 20) && rt->used + n > rt->limit) {
        return NULL;
    }
    big_t *b = rt->host.alloc(sizeof(big_t) + n);
    if (b == NULL) {
        if (n > ((size_t)16 << 20)) {
            return NULL;
        }
        js_oom(rt);
    }
    b->size = n;
    b->prev = NULL;
    b->next = rt->bigs;
    if (b->next != NULL) {
        b->next->prev = b;
    }
    rt->bigs = b;
    account(rt, n);
    return b + 1;
}

void *js_mallocz(js_rt *rt, size_t n)
{
    void *p = js_malloc(rt, n);
    if (p != NULL) {
        memset(p, 0, n);
    }
    return p;
}

void js_mfree(js_rt *rt, void *p, size_t n)
{
    if (p == NULL) {
        return;
    }
    if (n == 0) {
        n = 1;
    }
    if (n <= SMALL_MAX) {
        const int c      = class_of(n);
        *(void **)p      = rt->free_list[c];
        rt->free_list[c] = p;
        rt->used -= class_size[c];
        return;
    }
    big_t *b = (big_t *)p - 1;
    if (b->prev != NULL) {
        b->prev->next = b->next;
    } else {
        rt->bigs = b->next;
    }
    if (b->next != NULL) {
        b->next->prev = b->prev;
    }
    rt->used -= b->size;
    rt->host.free(b);
}

void *js_mrealloc(js_rt *rt, void *p, size_t old, size_t n)
{
    if (p != NULL && old <= SMALL_MAX && n <= SMALL_MAX && class_of(old) == class_of(n)) {
        return p;
    }
    void *q = js_malloc(rt, n);
    if (q == NULL) {
        return NULL;
    }
    if (p != NULL) {
        memcpy(q, p, old < n ? old : n);
        js_mfree(rt, p, old);
    }
    return q;
}

void *js_cell(js_rt *rt, int type, size_t size)
{
    gc_hdr *h = js_malloc(rt, size);
    if (h == NULL) {
        js_oom(rt);
    }
    memset(h, 0, size);
    h->size   = (uint32_t)size;
    h->type   = (uint8_t)type;
    h->next   = rt->cells;
    rt->cells = h;
    rt->ncells++;
    return h;
}

/* -- marking -------------------------------------------------------------------------------------- */

static void gray_push(js_rt *rt, gc_hdr *h)
{
    if (rt->ngray == rt->gray_cap) {
        h->mark           = 2; /* found again by the walk in drain() */
        rt->gray_overflow = 1;
        return;
    }
    rt->gray[rt->ngray++] = (jsval)(uintptr_t)h;
}

static inline void mark_cell(js_rt *rt, void *p)
{
    gc_hdr *h = p;
    if (h != NULL && h->mark == 0) {
        h->mark = 1;
        gray_push(rt, h);
    }
}

void js_mark(js_rt *rt, jsval v)
{
    const uint32_t t = js_tag(v);
    if (t == JS_TAG_OBJECT || t == JS_TAG_STRING || t == JS_TAG_SYMBOL || t == JS_TAG_CELL) {
        mark_cell(rt, js_ptr(v));
    }
}

static void mark_vals(js_rt *rt, const jsval *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        js_mark(rt, v[i]);
    }
}

void js_mark_frame(js_rt *rt, js_frame *fr)
{
    mark_cell(rt, fr->callee);
    mark_cell(rt, fr->f);
    js_mark(rt, fr->this_val);
    js_mark(rt, fr->new_target);
    if (fr->argv != NULL) {
        mark_vals(rt, fr->argv, (size_t)fr->argc);
    }
    mark_vals(rt, fr->slots, fr->f->nslots);
    if (fr->sp != NULL && fr->sp >= fr->stack) {
        mark_vals(rt, fr->stack, (size_t)(fr->sp - fr->stack));
    }
}

static void trace_object(js_rt *rt, js_obj *o)
{
    mark_cell(rt, o->proto);
    for (uint32_t i = 0; i < o->nprops; i++) {
        js_mark(rt, o->props[i].key);
        js_mark(rt, o->props[i].val);
    }
    if (o->elems != NULL) {
        mark_vals(rt, o->elems, o->cls == C_ARRAY || o->cls == C_ARGUMENTS ? o->len : o->ecap);
    }
    switch (o->cls) {
    case C_FUNCTION:
        mark_cell(rt, o->u.fn.f);
        if (o->u.fn.upv != NULL) {
            for (uint16_t i = 0; i < o->u.fn.f->nupv; i++) {
                mark_cell(rt, o->u.fn.upv[i]);
            }
        }
        mark_cell(rt, o->u.fn.home);
        js_mark(rt, o->u.fn.fields);
        break;
    case C_CFUNCTION:
        mark_cell(rt, o->u.cf.name);
        js_mark(rt, o->u.cf.data);
        break;
    case C_BOUND:
        js_mark(rt, o->u.bound.target);
        js_mark(rt, o->u.bound.this_val);
        mark_vals(rt, o->u.bound.args, (size_t)o->u.bound.argc);
        break;
    case C_BOOLEAN: case C_NUMBER: case C_STRING: case C_SYMBOL:
        js_mark(rt, o->u.prim);
        break;
    case C_REGEXP:
        mark_cell(rt, o->u.re.source);
        break;
    case C_MAP: case C_SET: case C_WEAKMAP: case C_WEAKSET:
        js_map_mark(rt, o->u.map);
        break;
    case C_PROMISE:
        js_promise_mark(rt, o);
        break;
    case C_GENERATOR:
        if (o->u.gen.frame != NULL) {
            js_mark_frame(rt, o->u.gen.frame);
        }
        js_mark(rt, o->u.gen.promise);
        js_mark(rt, o->u.gen.resolve);
        js_mark(rt, o->u.gen.reject);
        break;
    case C_ITER:
        js_mark(rt, o->u.it.target);
        js_mark(rt, o->u.it.extra);
        break;
    case C_FORIN:
        mark_vals(rt, o->u.forin.keys, o->u.forin.n);
        js_mark(rt, o->u.forin.obj);
        break;
    case C_HOST:
        if (o->u.host.cls->mark != NULL && o->u.host.ptr != NULL) {
            o->u.host.cls->mark(rt, o->u.host.ptr);
        }
        break;
    default: break;
    }
}

static void trace(js_rt *rt, gc_hdr *h)
{
    switch (h->type) {
    case GC_STRING: {
        js_str *s = (js_str *)h;
        if (s->rope) {
            mark_cell(rt, s->left);
            mark_cell(rt, s->right);
        }
        break;
    }
    case GC_SYMBOL: mark_cell(rt, ((js_sym *)h)->desc); break;
    case GC_BOX: js_mark(rt, ((js_box *)h)->v); break;
    case GC_ACCESSOR:
        js_mark(rt, ((js_acc *)h)->get);
        js_mark(rt, ((js_acc *)h)->set);
        break;
    case GC_FUNC: {
        js_func *f = (js_func *)h;
        mark_cell(rt, f->name);
        mark_cell(rt, f->file);
        mark_vals(rt, f->consts, f->nconsts);
        break;
    }
    case GC_OBJECT: trace_object(rt, (js_obj *)h); break;
    default: break;
    }
}

static void drain(js_rt *rt)
{
    for (;;) {
        while (rt->ngray > 0) {
            gc_hdr *h = (gc_hdr *)(uintptr_t)rt->gray[--rt->ngray];
            trace(rt, h);
        }
        if (!rt->gray_overflow) {
            return;
        }
        rt->gray_overflow = 0;
        for (gc_hdr *h = rt->cells; h != NULL; h = h->next) {
            if (h->mark == 2) {
                h->mark = 1;
                trace(rt, h);
                while (rt->ngray > 0) {
                    gc_hdr *g = (gc_hdr *)(uintptr_t)rt->gray[--rt->ngray];
                    trace(rt, g);
                }
            }
        }
    }
}

/* -- sweeping ------------------------------------------------------------------------------------- */

void js_free_frame(js_rt *rt, js_frame *fr)
{
    if (fr->owns_argv && fr->argv != NULL) {
        js_mfree(rt, fr->argv, sizeof(jsval) * (size_t)fr->argc);
    }
    js_mfree(rt, fr, fr->size);
}

static void finalize(js_rt *rt, gc_hdr *h)
{
    switch (h->type) {
    case GC_STRING: {
        js_str *s = (js_str *)h;
        if (h->flags & STR_OWNS) {
            js_mfree(rt, s->s, s->len + 1);
        }
        break;
    }
    case GC_FUNC: {
        js_func *f = (js_func *)h;
        js_mfree(rt, f->code, f->code_len);
        js_mfree(rt, f->consts, sizeof(jsval) * f->nconsts);
        js_mfree(rt, f->lines, sizeof(uint32_t) * 2 * f->nlines);
        js_mfree(rt, f->upv, sizeof(js_upvdesc) * f->nupv);
        break;
    }
    case GC_OBJECT: {
        js_obj *o = (js_obj *)h;
        js_mfree(rt, o->props, sizeof(js_prop) * o->pcap);
        if (o->hidx != NULL) {
            js_mfree(rt, o->hidx, sizeof(int32_t) * (o->hmask + 1));
        }
        js_mfree(rt, o->elems, sizeof(jsval) * o->ecap);
        switch (o->cls) {
        case C_FUNCTION:
            if (o->u.fn.upv != NULL) {
                js_mfree(rt, o->u.fn.upv, sizeof(js_box *) * o->u.fn.f->nupv);
            }
            break;
        case C_BOUND: js_mfree(rt, o->u.bound.args, sizeof(jsval) * (size_t)o->u.bound.argc); break;
        case C_REGEXP: js_regex_free(rt, o->u.re.re); break;
        case C_MAP: case C_SET: case C_WEAKMAP: case C_WEAKSET: js_map_free(rt, o->u.map); break;
        case C_PROMISE: js_promise_free(rt, o); break;
        case C_GENERATOR:
            if (o->u.gen.frame != NULL && o->u.gen.state != 2) {
                js_free_frame(rt, o->u.gen.frame);
            }
            break;
        case C_FORIN: js_mfree(rt, o->u.forin.keys, sizeof(jsval) * o->u.forin.cap); break;
        case C_HOST:
            if (o->u.host.cls->finalize != NULL && o->u.host.ptr != NULL) {
                o->u.host.cls->finalize(rt, o->u.host.ptr);
            }
            break;
        default: break;
        }
        break;
    }
    default: break;
    }
}

static void mark_roots(js_rt *rt)
{
    mark_cell(rt, rt->global);
    mark_cell(rt, rt->lex);
    for (int i = 0; i < PR_COUNT; i++) {
        mark_cell(rt, rt->proto[i]);
    }
    for (int i = 0; i < E_COUNT; i++) {
        mark_cell(rt, rt->error_ctor[i]);
    }
    mark_cell(rt, rt->array_ctor);
    mark_cell(rt, rt->promise_ctor);
    mark_cell(rt, rt->object_ctor);
    mark_cell(rt, rt->function_ctor);
    mark_cell(rt, rt->registry);
    mark_cell(rt, rt->throw_type_error);
    js_mark(rt, rt->array_values);
    for (int i = 0; i < A_COUNT; i++) {
        mark_cell(rt, rt->atom[i]);
    }
    for (int i = 0; i < S_COUNT; i++) {
        mark_cell(rt, rt->sym[i]);
    }
    js_mark(rt, rt->exc);
    js_mark(rt, rt->native_data);
    for (js_frame *f = rt->frame; f != NULL; f = f->prev) {
        js_mark_frame(rt, f);
    }
    for (uint32_t i = rt->jhead; i != rt->jtail; i = (i + 1) % rt->jcap) {
        js_mark(rt, rt->jobs[i].fn);
        js_mark(rt, rt->jobs[i].arg);
        js_mark(rt, rt->jobs[i].resolve);
        js_mark(rt, rt->jobs[i].reject);
        mark_cell(rt, rt->jobs[i].gen);
    }
    mark_cell(rt, rt->unhandled);
    mark_vals(rt, rt->iter_next, 2);
    mark_vals(rt, rt->join_stack, (size_t)rt->njoin);
    mark_vals(rt, rt->roots, (size_t)rt->nroots);
    mark_vals(rt, rt->tmp, (size_t)rt->ntmp);
    if (rt->marker != NULL) {
        rt->marker(rt, rt->ctx);
    }
}

void js_gc(js_rt *rt)
{
    if (rt->in_gc || rt->dead) {
        return;
    }
    rt->in_gc = 1;
    mark_roots(rt);
    drain(rt);

    /* Interned strings are held weakly: one nothing else uses goes. */
    for (uint32_t b = 0; b <= rt->imask; b++) {
        js_str **pp = &rt->itab[b];
        while (*pp != NULL) {
            if ((*pp)->h.mark == 0) {
                rt->icount--;
                *pp = (*pp)->inext;
            } else {
                pp = &(*pp)->inext;
            }
        }
    }
    gc_hdr **pp = &rt->cells;
    while (*pp != NULL) {
        gc_hdr *h = *pp;
        if (h->mark != 0) {
            h->mark = 0;
            pp      = &h->next;
        } else {
            *pp = h->next;
            finalize(rt, h);
            rt->ncells--;
            js_mfree(rt, h, h->size);
        }
    }
    rt->since_gc   = 0;
    rt->gc_pending = 0;
    rt->threshold  = rt->used > ((size_t)2 << 20) ? rt->used : ((size_t)2 << 20);
    rt->in_gc      = 0;
}

void js_gc_safepoint(js_rt *rt)
{
    if (!rt->gc_pending) {
        return;
    }
    js_gc(rt);
    /* Still past the limit with only the living left: the script is
     * holding on to it all, and is stopped. */
    if (rt->used > rt->limit) {
        rt->terminating = 1;
        rt->stopped     = 2;
    }
}

void js_push_tmp(js_rt *rt, jsval v)
{
    if (rt->ntmp == rt->tmp_cap) {
        const int cap = rt->tmp_cap * 2 + 32;
        rt->tmp       = js_mrealloc(rt, rt->tmp, sizeof(jsval) * (size_t)rt->tmp_cap, sizeof(jsval) * (size_t)cap);
        rt->tmp_cap   = cap;
    }
    rt->tmp[rt->ntmp++] = v;
}

void js_pop_tmp(js_rt *rt, int n)
{
    rt->ntmp -= n;
}

int js_root(js_rt *rt, jsval v)
{
    if (rt->roots_free >= 0) {
        const int h    = rt->roots_free;
        rt->roots_free = (int)(int64_t)js_num(rt->roots[h]);
        rt->roots[h]   = v;
        return h;
    }
    if (rt->nroots == rt->roots_cap) {
        const int cap = rt->roots_cap * 2 + 16;
        rt->roots     = js_mrealloc(rt, rt->roots, sizeof(jsval) * (size_t)rt->roots_cap, sizeof(jsval) * (size_t)cap);
        rt->roots_cap = cap;
    }
    rt->roots[rt->nroots] = v;
    return rt->nroots++;
}

void js_unroot(js_rt *rt, int h)
{
    if (h < 0 || h >= rt->nroots) {
        return;
    }
    rt->roots[h]   = js_number((double)rt->roots_free); /* a number: nothing to mark */
    rt->roots_free = h;
}

jsval js_rooted(js_rt *rt, int h)
{
    return h >= 0 && h < rt->nroots ? rt->roots[h] : JS_UNDEFINED;
}

void js_set_marker(js_rt *rt, void (*mark)(js_rt *rt, void *ctx))
{
    rt->marker = mark;
}

size_t js_heap_used(js_rt *rt)
{
    return rt->used;
}

void *js_rt_ctx(js_rt *rt)
{
    return rt->ctx;
}

/* -- UTF-8 ----------------------------------------------------------------------------------------- */

int js_utf8_put(char *o, uint32_t cp)
{
    if (cp < 0x80) {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* The code point at *i, which moves past it. A byte that starts nothing
 * valid stands for itself, as U+FFFD would lose it. */
uint32_t js_utf8_decode(const char *s, uint32_t n, uint32_t *i)
{
    const uint8_t c = (uint8_t)s[*i];
    if (c < 0x80) {
        (*i)++;
        return c;
    }
    if (c >= 0xC0 && c < 0xE0 && *i + 1 < n) {
        const uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | ((uint8_t)s[*i + 1] & 0x3F);
        *i += 2;
        return cp;
    }
    if (c >= 0xE0 && c < 0xF0 && *i + 2 < n) {
        const uint32_t cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)((uint8_t)s[*i + 1] & 0x3F) << 6) |
                            ((uint8_t)s[*i + 2] & 0x3F);
        *i += 3;
        return cp;
    }
    if (c >= 0xF0 && *i + 3 < n) {
        const uint32_t cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)((uint8_t)s[*i + 1] & 0x3F) << 12) |
                            ((uint32_t)((uint8_t)s[*i + 2] & 0x3F) << 6) | ((uint8_t)s[*i + 3] & 0x3F);
        *i += 4;
        return cp;
    }
    (*i)++;
    return c;
}

/* -- strings --------------------------------------------------------------------------------------- */

void js_str_finish(js_str *s)
{
    /* Character by character, the same way seek16() walks, so the two
     * always agree - a stray continuation byte is a unit of its own. */
    const uint8_t *p     = (const uint8_t *)s->s;
    uint32_t       units = 0, i = 0;
    int            ascii = 1;
    while (i < s->len) {
        const uint8_t c = p[i];
        if (c < 0x80) {
            units++;
            i++;
            continue;
        }
        ascii          = 0;
        uint32_t width = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (i + width > s->len) {
            width = 1;
        }
        units += c >= 0xF0 && width == 4 ? 2 : 1;
        i += width;
    }
    s->len16 = units;
    s->ascii = (uint8_t)ascii;
}

js_str *js_str_alloc(js_rt *rt, size_t n)
{
    if (n > 0x3FFFFFFF) {
        return NULL;
    }
    js_str *s = js_malloc(rt, sizeof(js_str) + n + 1);
    if (s == NULL) {
        return NULL;
    }
    memset(s, 0, sizeof(js_str));
    s->h.size  = (uint32_t)(sizeof(js_str) + n + 1);
    s->h.type  = GC_STRING;
    s->h.next  = rt->cells;
    rt->cells  = &s->h;
    rt->ncells++;
    s->len     = (uint32_t)n;
    s->s       = s->data;
    s->s[n]    = '\0';
    return s;
}

js_str *js_str_new(js_rt *rt, const char *p, size_t n)
{
    js_str *s = js_str_alloc(rt, n);
    if (s == NULL) {
        return NULL;
    }
    memcpy(s->s, p, n);
    js_str_finish(s);
    return s;
}

jsval js_str_val(js_rt *rt, const char *p)
{
    js_str *s = js_str_new(rt, p, strlen(p));
    return s != NULL ? MK_STR(s) : JS_EXCEPTION;
}

/* A high surrogate's three bytes followed by a low one's: one character,
 * as UTF-8 has it. Concatenation can bring the two halves together. */
static size_t join_surrogates(char *s, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t *p = (const uint8_t *)s + i;
        if (i + 6 <= n && p[0] == 0xED && p[1] >= 0xA0 && p[1] <= 0xAF && p[3] == 0xED && p[4] >= 0xB0 &&
            p[4] <= 0xBF) {
            const uint32_t hi = 0xD000 | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            const uint32_t lo = 0xD000 | ((uint32_t)(p[4] & 0x3F) << 6) | (p[5] & 0x3F);
            o += (size_t)js_utf8_put(s + o, 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00));
            i += 6;
        } else {
            s[o++] = s[i++];
        }
    }
    return o;
}

static void copy_rope(const js_str *s, char *dst)
{
    while (s->rope) {
        /* Into the shallower half, and along the deeper: the C stack only
         * grows with the logarithm of the rope's size. */
        if (s->left->depth <= s->right->depth) {
            copy_rope(s->left, dst);
            dst += s->left->len;
            s = s->right;
        } else {
            copy_rope(s->right, dst + s->left->len);
            s = s->left;
        }
    }
    memcpy(dst, s->s, s->len);
}

const char *js_str_flat(js_rt *rt, js_str *s)
{
    if (!s->rope) {
        return s->s;
    }
    char *buf = js_malloc(rt, (size_t)s->len + 1);
    if (buf == NULL) {
        js_oom(rt);
    }
    copy_rope(s, buf);
    buf[s->len] = '\0';
    const int both_wide = !s->left->ascii && !s->right->ascii;
    s->rope  = 0;
    s->depth = 0;
    s->left = s->right = NULL;
    s->s    = buf;
    s->h.flags |= STR_OWNS;
    if (both_wide) {
        const uint32_t n = (uint32_t)join_surrogates(buf, s->len);
        if (n != s->len) {
            /* Shorter now: the block keeps its size for the free. */
            buf[n] = '\0';
            char *c = js_malloc(rt, n + 1);
            memcpy(c, buf, n + 1);
            js_mfree(rt, buf, (size_t)s->len + 1);
            s->s   = c;
            s->len = n;
            js_str_finish(s);
        }
    }
    return s->s;
}

js_str *js_str_concat(js_rt *rt, js_str *a, js_str *b)
{
    if (a->len == 0) {
        return b;
    }
    if (b->len == 0) {
        return a;
    }
    const size_t n = (size_t)a->len + b->len;
    if (n > 0x3FFFFFFF) {
        return NULL;
    }
    if (n < 256) {
        js_str *s = js_str_alloc(rt, n);
        if (s == NULL) {
            return NULL;
        }
        memcpy(s->s, js_str_flat(rt, a), a->len);
        memcpy(s->s + a->len, js_str_flat(rt, b), b->len);
        if (!a->ascii && !b->ascii) {
            s->len    = (uint32_t)join_surrogates(s->s, n);
            s->s[s->len] = '\0';
            js_str_finish(s);
        } else {
            s->ascii = a->ascii && b->ascii;
            s->len16 = a->len16 + b->len16;
        }
        return s;
    }
    js_str *s = js_cell(rt, GC_STRING, sizeof(js_str));
    s->len    = (uint32_t)n;
    s->len16  = a->len16 + b->len16;
    s->ascii  = a->ascii && b->ascii;
    s->rope   = 1;
    s->left   = a;
    s->right  = b;
    const int d = (a->depth > b->depth ? a->depth : b->depth) + 1;
    s->depth  = (uint8_t)(d > 250 ? 250 : d);
    return s;
}

uint32_t js_str_hash(js_rt *rt, js_str *s)
{
    if (s->h.flags & STR_HASHED) {
        return s->hash;
    }
    const uint8_t *p = (const uint8_t *)js_str_flat(rt, s);
    uint32_t       h = 2166136261u;
    for (uint32_t i = 0; i < s->len; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    s->hash = h;
    s->h.flags |= STR_HASHED;
    return h;
}

int js_str_eq(js_rt *rt, js_str *a, js_str *b)
{
    if (a == b) {
        return 1;
    }
    if (a->len != b->len || (a->interned && b->interned)) {
        return 0;
    }
    if ((a->h.flags & b->h.flags & STR_HASHED) && a->hash != b->hash) {
        return 0;
    }
    return memcmp(js_str_flat(rt, a), js_str_flat(rt, b), a->len) == 0;
}

/* In UTF-16 order, as the language compares strings. UTF-8's byte order is
 * code point order, which is the same except between a character above
 * U+FFFF (a surrogate pair, D800...) and one from U+E000 to U+FFFF: so the
 * bytes decide, unless the first difference is between two such. */
int js_str_cmp(js_rt *rt, js_str *a, js_str *b)
{
    const char    *p = js_str_flat(rt, a), *q = js_str_flat(rt, b);
    const uint32_t n = a->len < b->len ? a->len : b->len;
    uint32_t       i = 0;
    while (i < n && p[i] == q[i]) {
        i++;
    }
    if (i == n) {
        return a->len < b->len ? -1 : a->len > b->len ? 1 : 0;
    }
    if ((uint8_t)p[i] < 0xEE || (uint8_t)q[i] < 0xEE) {
        return (uint8_t)p[i] < (uint8_t)q[i] ? -1 : 1;
    }
    uint32_t s = i;
    while (s > 0 && ((uint8_t)p[s] & 0xC0) == 0x80) {
        s--;
    }
    uint32_t       ia = s, ib = s;
    const uint32_t ca = js_utf8_decode(p, a->len, &ia), cb = js_utf8_decode(q, b->len, &ib);
    const uint32_t ua = ca >= 0x10000 ? 0xD800 + ((ca - 0x10000) >> 10) : ca;
    const uint32_t ub = cb >= 0x10000 ? 0xD800 + ((cb - 0x10000) >> 10) : cb;
    if (ua != ub) {
        return ua < ub ? -1 : 1;
    }
    return ca < cb ? -1 : ca > cb ? 1 : 0;
}

int js_str_is_index(js_rt *rt, js_str *s, uint32_t *idx)
{
    if (s->h.flags & STR_INDEX) {
        *idx = s->index;
        return 1;
    }
    if (s->h.flags & STR_NOTINDEX) {
        return 0;
    }
    const char *p  = js_str_flat(rt, s);
    int         ok = s->len > 0 && s->len <= 10 && (s->len == 1 || p[0] != '0');
    uint64_t    v  = 0;
    for (uint32_t i = 0; ok && i < s->len; i++) {
        if (p[i] < '0' || p[i] > '9') {
            ok = 0;
        } else {
            v = v * 10 + (uint64_t)(p[i] - '0');
        }
    }
    if (ok && v < 4294967295u) {
        s->index = (uint32_t)v;
        s->h.flags |= STR_INDEX;
        *idx = s->index;
        return 1;
    }
    s->h.flags |= STR_NOTINDEX;
    return 0;
}

/* -- interning ------------------------------------------------------------------------------------- */

static uint32_t hash_bytes(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    }
    return h;
}

static void intern_grow(js_rt *rt)
{
    const uint32_t ncap = (rt->imask + 1) * 2;
    js_str       **nt   = js_mallocz(rt, sizeof(js_str *) * ncap);
    for (uint32_t b = 0; b <= rt->imask; b++) {
        js_str *s = rt->itab[b];
        while (s != NULL) {
            js_str *next  = s->inext;
            const uint32_t k = s->hash & (ncap - 1);
            s->inext      = nt[k];
            nt[k]         = s;
            s             = next;
        }
    }
    js_mfree(rt, rt->itab, sizeof(js_str *) * (rt->imask + 1));
    rt->itab  = nt;
    rt->imask = ncap - 1;
}

static void intern_insert(js_rt *rt, js_str *s, uint32_t h)
{
    s->hash = h;
    s->h.flags |= STR_HASHED;
    s->interned = 1;
    const uint32_t k = h & rt->imask;
    s->inext         = rt->itab[k];
    rt->itab[k]      = s;
    if (++rt->icount > rt->imask + 1) {
        intern_grow(rt);
    }
}

js_str *js_intern(js_rt *rt, const char *p, size_t n)
{
    const uint32_t h = hash_bytes(p, n);
    for (js_str *s = rt->itab[h & rt->imask]; s != NULL; s = s->inext) {
        if (s->hash == h && s->len == n && memcmp(s->s, p, n) == 0) {
            if (rt->in_gc == 0 && s->h.mark == 0) {
                /* nothing: marks are only set during a collection */
            }
            return s;
        }
    }
    js_str *s = js_str_new(rt, p, n);
    if (s == NULL) {
        js_oom(rt);
    }
    intern_insert(rt, s, h);
    return s;
}

js_str *js_intern_str(js_rt *rt, js_str *s)
{
    if (s->interned) {
        return s;
    }
    const char    *p = js_str_flat(rt, s);
    const uint32_t h = js_str_hash(rt, s);
    for (js_str *t = rt->itab[h & rt->imask]; t != NULL; t = t->inext) {
        if (t->hash == h && t->len == s->len && memcmp(t->s, p, s->len) == 0) {
            return t;
        }
    }
    intern_insert(rt, s, h);
    return s;
}

js_str *js_atom_cstr(js_rt *rt, const char *s)
{
    return js_intern(rt, s, strlen(s));
}

/* -- UTF-16 positions ------------------------------------------------------------------------------- */

/* Walks to UTF-16 index i16 from the nearest known place: returns the byte
 * where the character holding it starts, and in *second whether i16 is the
 * second half of a surrogate pair. */
static uint32_t seek16(js_rt *rt, js_str *s, uint32_t i16, int *second)
{
    const char *p = js_str_flat(rt, s);
    *second       = 0;
    if (s->ascii) {
        return i16;
    }
    uint32_t u = 0, b = 0;
    if (s->c16 <= i16 && s->cb <= s->len) {
        u = s->c16;
        b = s->cb;
    }
    while (b < s->len) {
        const uint8_t c = (uint8_t)p[b];
        uint32_t      width = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (b + width > s->len) {
            width = 1;
        }
        const uint32_t units = c >= 0xF0 && width == 4 ? 2 : 1;
        if (u + units > i16) {
            *second = u != i16;
            break;
        }
        u += units;
        b += width;
    }
    s->c16 = u;
    s->cb  = b;
    return b;
}

/* The other way: how many UTF-16 units come before byte b. */
uint32_t js_str_index16(js_rt *rt, js_str *s, uint32_t b)
{
    const char *p = js_str_flat(rt, s);
    if (s->ascii) {
        return b;
    }
    uint32_t u = 0, i = 0;
    if (s->cb <= b && s->c16 <= s->len16) {
        u = s->c16;
        i = s->cb;
    }
    while (i < b && i < s->len) {
        const uint8_t c     = (uint8_t)p[i];
        uint32_t      width = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (i + width > s->len) {
            width = 1;
        }
        u += c >= 0xF0 && width == 4 ? 2 : 1;
        i += width;
    }
    s->c16 = u;
    s->cb  = i;
    return u;
}

uint32_t js_str_byte_at(js_rt *rt, js_str *s, uint32_t i16)
{
    int second;
    if (i16 >= s->len16) {
        return s->len;
    }
    return seek16(rt, s, i16, &second);
}

int js_str_unit(js_rt *rt, js_str *s, uint32_t i16)
{
    if (i16 >= s->len16) {
        return -1;
    }
    const char *p = js_str_flat(rt, s);
    if (s->ascii) {
        return (uint8_t)p[i16];
    }
    int            second;
    uint32_t       b  = seek16(rt, s, i16, &second);
    const uint32_t cp = js_utf8_decode(p, s->len, &b);
    if (cp >= 0x10000) {
        return second ? (int)(0xDC00 + ((cp - 0x10000) & 0x3FF)) : (int)(0xD800 + ((cp - 0x10000) >> 10));
    }
    return (int)cp;
}

js_str *js_str_sub(js_rt *rt, js_str *s, uint32_t from, uint32_t to)
{
    if (to > s->len16) {
        to = s->len16;
    }
    if (from >= to) {
        return rt->atom[A_empty];
    }
    if (from == 0 && to == s->len16) {
        return s;
    }
    const char *p = js_str_flat(rt, s);
    if (s->ascii) {
        js_str *r = js_str_new(rt, p + from, to - from);
        return r;
    }
    int      sf, st;
    uint32_t bf = seek16(rt, s, from, &sf);
    uint32_t bt = to >= s->len16 ? s->len : seek16(rt, s, to, &st);
    if (to >= s->len16) {
        st = 0;
    }
    /* Cut through a pair: the half kept becomes a lone surrogate. */
    char     head[4], tail[4];
    int      hn = 0, tn = 0;
    if (sf) {
        uint32_t       i  = bf;
        const uint32_t cp = js_utf8_decode(p, s->len, &i);
        hn                = js_utf8_put(head, 0xDC00 + ((cp - 0x10000) & 0x3FF));
        bf                = i;
    }
    if (st) {
        uint32_t       i  = bt;
        const uint32_t cp = js_utf8_decode(p, s->len, &i);
        tn                = js_utf8_put(tail, 0xD800 + ((cp - 0x10000) >> 10));
    }
    if (bt < bf) {
        bt = bf;
    }
    js_str *r = js_str_alloc(rt, (size_t)hn + (bt - bf) + (size_t)tn);
    if (r == NULL) {
        return NULL;
    }
    memcpy(r->s, head, (size_t)hn);
    memcpy(r->s + hn, p + bf, bt - bf);
    memcpy(r->s + hn + (bt - bf), tail, (size_t)tn);
    js_str_finish(r);
    return r;
}

js_str *js_str_from_units(js_rt *rt, const uint16_t *u, size_t n)
{
    js_buf b;
    js_buf_init(&b, rt);
    for (size_t i = 0; i < n; i++) {
        uint32_t cp = u[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00u);
            i++;
        }
        js_buf_cp(&b, cp);
    }
    return js_buf_done(&b);
}

/* -- buffers -------------------------------------------------------------------------------------- */

void js_buf_init(js_buf *b, js_rt *rt)
{
    b->rt     = rt;
    b->p      = NULL;
    b->n      = 0;
    b->cap    = 0;
    b->failed = 0;
}

static int buf_room(js_buf *b, size_t more)
{
    if (b->failed) {
        return 0;
    }
    if (b->n + more + 1 <= b->cap) {
        return 1;
    }
    size_t cap = b->cap ? b->cap * 2 : 64;
    while (cap < b->n + more + 1) {
        cap *= 2;
    }
    if (cap > ((size_t)1 << 30)) {
        b->failed = 1;
        return 0;
    }
    char *p = js_mrealloc(b->rt, b->p, b->cap, cap);
    if (p == NULL) {
        b->failed = 1;
        return 0;
    }
    b->p   = p;
    b->cap = cap;
    return 1;
}

void js_buf_put(js_buf *b, const char *s, size_t n)
{
    if (buf_room(b, n)) {
        memcpy(b->p + b->n, s, n);
        b->n += n;
    }
}

void js_buf_putc(js_buf *b, char c)
{
    if (buf_room(b, 1)) {
        b->p[b->n++] = c;
    }
}

void js_buf_puts(js_buf *b, const char *s)
{
    js_buf_put(b, s, strlen(s));
}

void js_buf_str(js_buf *b, js_str *s)
{
    js_buf_put(b, js_str_flat(b->rt, s), s->len);
}

void js_buf_cp(js_buf *b, uint32_t cp)
{
    char t[4];
    js_buf_put(b, t, (size_t)js_utf8_put(t, cp));
}

void js_buf_printf(js_buf *b, const char *fmt, ...)
{
    char    t[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = js_vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    js_buf_put(b, t, (size_t)(n < (int)sizeof(t) ? n : (int)sizeof(t) - 1));
}

js_str *js_buf_done(js_buf *b)
{
    if (b->failed) {
        js_buf_free(b);
        return NULL;
    }
    js_str *s = js_str_new(b->rt, b->p != NULL ? b->p : "", b->n);
    js_buf_free(b);
    return s;
}

void js_buf_free(js_buf *b)
{
    js_mfree(b->rt, b->p, b->cap);
    b->p   = NULL;
    b->cap = b->n = 0;
}

/* -- formatting, for messages --------------------------------------------------------------------- */

int js_vsnprintf(char *out, size_t cap, const char *f, va_list ap)
{
    size_t n = 0;
#define PUT(c)                    \
    do {                          \
        if (n + 1 < cap) {        \
            out[n] = (char)(c);   \
        }                         \
        n++;                      \
    } while (0)
    for (; *f != '\0'; f++) {
        if (*f != '%') {
            PUT(*f);
            continue;
        }
        f++;
        int prec = -1, lng = 0;
        if (*f == '.' && f[1] == '*') {
            prec = va_arg(ap, int);
            f += 2;
        }
        while (*f == 'l' || *f == 'z') {
            lng++;
            f++;
        }
        switch (*f) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (s == NULL) {
                s = "(null)";
            }
            for (int i = 0; s[i] != '\0' && (prec < 0 || i < prec); i++) {
                PUT(s[i]);
            }
            break;
        }
        case 'c': {
            /* Taken before PUT, which reads its argument only while there is room. */
            const int ch = va_arg(ap, int);
            PUT(ch);
            break;
        }
        case 'd': case 'u': case 'x': {
            uint64_t v;
            int      neg = 0;
            if (*f == 'd') {
                const int64_t s = lng ? va_arg(ap, int64_t) : va_arg(ap, int);
                neg             = s < 0;
                v               = neg ? (uint64_t)(-(s + 1)) + 1 : (uint64_t)s;
            } else {
                v = lng ? va_arg(ap, uint64_t) : va_arg(ap, unsigned);
            }
            char      d[24];
            int       k    = 0;
            const int base = *f == 'x' ? 16 : 10;
            do {
                d[k++] = "0123456789abcdef"[v % (uint64_t)base];
                v /= (uint64_t)base;
            } while (v != 0);
            if (neg) {
                PUT('-');
            }
            while (k > 0) {
                k--; /* not in PUT's argument: with the buffer full it is not read, and this never ended */
                PUT(d[k]);
            }
            break;
        }
        case '%': PUT('%'); break;
        default: PUT('%'); PUT(*f); break;
        }
    }
    if (cap > 0) {
        out[n < cap ? n : cap - 1] = '\0';
    }
#undef PUT
    return (int)n;
}

int js_snprintf(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = js_vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}

/* -- the public string calls --------------------------------------------------------------------- */

jsval js_string(js_rt *rt, const char *s, size_t n)
{
    js_str *r = js_str_new(rt, s, n);
    return r != NULL ? MK_STR(r) : JS_EXCEPTION;
}

jsval js_cstring(js_rt *rt, const char *s)
{
    return js_string(rt, s, strlen(s));
}

jsval js_stringf(js_rt *rt, const char *fmt, ...)
{
    char    t[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = js_vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    return js_string(rt, t, (size_t)(n < (int)sizeof(t) ? n : (int)sizeof(t) - 1));
}

const char *js_string_bytes(js_rt *rt, jsval v, size_t *len)
{
    if (!js_is_string(v)) {
        if (len != NULL) {
            *len = 0;
        }
        return "";
    }
    js_str *s = V_STR(v);
    if (len != NULL) {
        *len = s->len;
    }
    return js_str_flat(rt, s);
}

const char *js_cstr(js_rt *rt, jsval v)
{
    return js_string_bytes(rt, v, NULL);
}

/* -- realms --------------------------------------------------------------------------------------- */

js_rt *js_rt_new(const js_host_t *host, void *ctx, size_t limit)
{
    if (!classes_ready) {
        classes_init();
    }
    js_rt *rt = host->alloc(sizeof(js_rt));
    if (rt == NULL) {
        return NULL;
    }
    memset(rt, 0, sizeof(*rt));
    rt->host       = *host;
    rt->ctx        = ctx;
    rt->limit      = limit != 0 ? limit : ((size_t)256 << 20);
    rt->threshold  = (size_t)2 << 20;
    rt->roots_free = -1;
    rt->exc        = JS_UNDEFINED;
    rt->native_data = JS_UNDEFINED;
    rt->array_values = JS_UNDEFINED;
    js_jmpbuf jb;
    rt->jmp = &jb;
    if (js_setjmp(&jb) != 0) {
        rt->jmp = NULL;
        js_rt_free(rt);
        return NULL;
    }
    rt->gray_cap = 4096;
    rt->gray     = js_malloc(rt, sizeof(jsval) * rt->gray_cap);
    rt->imask    = 1023;
    rt->itab     = js_mallocz(rt, sizeof(js_str *) * 1024);
    rt->jcap     = 256;
    rt->jobs     = js_malloc(rt, sizeof(js_job) * rt->jcap);
#define X(n) rt->atom[A_##n] = js_atom_cstr(rt, #n);
    JS_ATOMS(X)
#undef X
    rt->atom[A_empty]     = js_atom_cstr(rt, "");
    rt->atom[A_catch]     = js_atom_cstr(rt, "catch");
    rt->atom[A___proto__] = js_atom_cstr(rt, "__proto__");
    const uint32_t r = host->random != NULL ? host->random() : 0x9E3779B9u;
    rt->rnd[0] = r | 1, rt->rnd[1] = r * 2654435761u + 7, rt->rnd[2] = 0x6C078965u ^ r, rt->rnd[3] = 0x2545F491u;
    rt->time_origin_us = host->mono_us != NULL ? host->mono_us() : 0;
    char probe;
    const size_t stack = host->stack_size != 0 ? host->stack_size : (size_t)64 << 10;
    rt->stack_low      = &probe - (stack - stack / 4 > ((size_t)24 << 10) ? stack - ((size_t)24 << 10) : stack / 2);

    js_init_core(rt);
    js_init_iter(rt);
    js_init_array(rt);
    js_init_string(rt);
    js_init_number(rt);
    js_init_json(rt);
    js_init_date(rt);
    js_init_regexp(rt);
    js_init_collections(rt);
    js_init_promise(rt);
    rt->jmp = NULL;
    js_gc(rt);
    return rt;
}

void js_rt_free(js_rt *rt)
{
    if (rt == NULL) {
        return;
    }
    /* Host objects first: their finalizers may own things outside the heap. */
    for (gc_hdr *h = rt->cells; h != NULL; h = h->next) {
        if (h->type == GC_OBJECT && ((js_obj *)h)->cls == C_HOST) {
            js_obj *o = (js_obj *)h;
            if (o->u.host.cls->finalize != NULL && o->u.host.ptr != NULL) {
                o->u.host.cls->finalize(rt, o->u.host.ptr);
                o->u.host.ptr = NULL;
            }
        }
    }
    big_t *b = rt->bigs;
    while (b != NULL) {
        big_t *next = b->next;
        rt->host.free(b);
        b = next;
    }
    chunk_t *k = rt->chunks;
    while (k != NULL) {
        chunk_t *next = k->next;
        rt->host.free(k);
        k = next;
    }
    void (*hfree)(void *) = rt->host.free;
    hfree(rt);
}

/* The host's entry points: each sets where out of memory lands, unless an
 * outer one already has. */
int js_guard_enter(js_rt *rt, void *jb);
int js_guard_enter(js_rt *rt, void *jb)
{
    if (rt->jmp != NULL) {
        return 0;
    }
    rt->jmp = jb;
    return 1;
}

#define GUARD(rt, fail)                     \
    js_jmpbuf jb_;                          \
    const int outer_ = rt->jmp == NULL;     \
    if (outer_) {                           \
        rt->jmp = &jb_;                     \
        if (js_setjmp(&jb_) != 0) {         \
            rt->jmp   = NULL;               \
            rt->frame = NULL;               \
            rt->ntmp  = 0;                  \
            fail;                           \
        }                                   \
    }
#define UNGUARD(rt)    \
    if (outer_) {      \
        rt->jmp = NULL; \
    }

void js_set_interrupt(js_rt *rt, int (*cb)(js_rt *rt, void *ctx))
{
    rt->interrupt = cb;
}

void js_set_budget(js_rt *rt, uint64_t n)
{
    rt->budget = n;
}

int js_was_stopped(js_rt *rt)
{
    return rt->stopped != 0 || rt->dead;
}

static void run_start(js_rt *rt)
{
    if (rt->frame == NULL && rt->cdepth == 0) {
        rt->steps       = 0;
        rt->stopped     = 0;
        rt->terminating = 0;
    }
}

static void run_end(js_rt *rt)
{
    if (rt->frame == NULL && rt->cdepth == 0) {
        rt->terminating = 0;
    }
}

int js_eval(js_rt *rt, const char *src, size_t len, const char *file, jsval *result)
{
    if (rt->dead) {
        return -1;
    }
    GUARD(rt, return -1)
    run_start(rt);
    jsval    r = JS_EXCEPTION;
    js_func *f = js_compile(rt, src, len, file, 0);
    if (f != NULL) {
        r = js_run_script(rt, f);
    }
    run_end(rt);
    UNGUARD(rt)
    if (result != NULL) {
        *result = r == JS_EXCEPTION ? JS_UNDEFINED : r;
    }
    return r == JS_EXCEPTION ? -1 : 0;
}

int js_call(js_rt *rt, jsval f, jsval this_val, int argc, jsval *argv, jsval *result)
{
    if (rt->dead) {
        return -1;
    }
    GUARD(rt, return -1)
    run_start(rt);
    const jsval r = js_call_v(rt, f, this_val, argc, argv);
    run_end(rt);
    UNGUARD(rt)
    if (result != NULL) {
        *result = r == JS_EXCEPTION ? JS_UNDEFINED : r;
    }
    return r == JS_EXCEPTION ? -1 : 0;
}

int js_construct(js_rt *rt, jsval f, int argc, jsval *argv, jsval *result)
{
    if (rt->dead) {
        return -1;
    }
    GUARD(rt, return -1)
    run_start(rt);
    const jsval r = js_construct_v(rt, f, argc, argv, f);
    run_end(rt);
    UNGUARD(rt)
    if (result != NULL) {
        *result = r == JS_EXCEPTION ? JS_UNDEFINED : r;
    }
    return r == JS_EXCEPTION ? -1 : 0;
}

void js_run_jobs_inner(js_rt *rt);

void js_run_jobs(js_rt *rt)
{
    if (rt->dead) {
        return;
    }
    GUARD(rt, return )
    run_start(rt);
    js_run_jobs_inner(rt);
    run_end(rt);
    UNGUARD(rt)
}

int js_jobs_pending(js_rt *rt)
{
    return rt->jhead != rt->jtail;
}

jsval js_exception(js_rt *rt)
{
    const jsval e = rt->exc;
    rt->exc       = JS_UNDEFINED;
    rt->has_exc   = 0;
    return e;
}
