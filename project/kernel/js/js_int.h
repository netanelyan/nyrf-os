/* The engine's insides, shared by its files. See include/kernel/js.h for
 * what it offers and kernel/js/js_rt.c for how memory and the collector
 * work.
 *
 * The pieces, in the order a script meets them:
 *
 *   js_parse.c    source to a tree: a lexer that knows when '/' starts a
 *                 regular expression, and a recursive-descent parser that
 *                 reads (a, b) => a + b as an expression first and turns it
 *                 into parameters when the arrow comes
 *   js_compile.c  the tree to bytecode: every name resolved first, so a
 *                 variable an inner function captures lives in a box from
 *                 the start and the rest stay plain slots in the frame
 *   js_vm.c       the interpreter: frames on the heap, so a call from
 *                 JavaScript to JavaScript never grows the C stack, and a
 *                 generator or an async function is a frame put aside
 *   js_obj.c      objects, properties, arrays, conversions
 *   js_rt.c       the heap, the collector, strings and their interning
 *   js_num.c      numbers to text and back, exactly; the functions of Math
 *   js_lib_*.c    the built-in objects; js_regexp.c the regular expressions
 *
 * Everything here runs on one thread of one realm at a time: nothing is
 * locked, and nothing may be reached from an interrupt. */
#ifndef NYRF_JS_INT_H
#define NYRF_JS_INT_H

#include <kernel/js.h>

/* What both hosts' C libraries have. */
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);

/* Jumping back out, for running out of memory and for syntax errors deep
 * in the parser. Our own on x86-64 (js_rt.c): the System V ABI keeps no
 * vector registers across calls, so six registers, the stack and the
 * return address are all there is. A Windows build for testing on the
 * host uses its C library's. */
#if defined(_WIN32)
#include <setjmp.h>
typedef jmp_buf js_jmpbuf;
#define js_setjmp(b)  setjmp(*(b))
#define js_longjmp(b) longjmp(*(b), 1)
#else
typedef struct {
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip;
} js_jmpbuf;
int  js_setjmp(js_jmpbuf *b) __attribute__((returns_twice));
void js_longjmp(js_jmpbuf *b) __attribute__((noreturn));
#endif

#define JS_UNUSED(x) (void)(x)
#define JS_MIN(a, b) ((a) < (b) ? (a) : (b))
#define JS_MAX(a, b) ((a) > (b) ? (a) : (b))

/* -- values ---------------------------------------------------------------------------------------- */

#define JS_PAYLOAD 0x0000FFFFFFFFFFFFull

static inline void *js_ptr(jsval v)
{
    return (void *)(intptr_t)((int64_t)(v << 16) >> 16); /* sign-extended: kernel addresses are high */
}

static inline jsval js_mk(uint32_t tag, const void *p)
{
    return ((uint64_t)tag << 48) | ((uint64_t)(uintptr_t)p & JS_PAYLOAD);
}

typedef struct js_str   js_str;
typedef struct js_sym   js_sym;
typedef struct js_obj   js_obj;
typedef struct js_func  js_func;
typedef struct js_frame js_frame;

#define V_OBJ(v) ((js_obj *)js_ptr(v))
#define V_STR(v) ((js_str *)js_ptr(v))
#define V_SYM(v) ((js_sym *)js_ptr(v))
#define MK_OBJ(p) js_mk(JS_TAG_OBJECT, (p))
#define MK_STR(p) js_mk(JS_TAG_STRING, (p))
#define MK_SYM(p) js_mk(JS_TAG_SYMBOL, (p))
#define MK_CELL(p) js_mk(JS_TAG_CELL, (p))

/* -- the heap's cells ------------------------------------------------------------------------------ */

enum { GC_STRING = 1, GC_SYMBOL, GC_OBJECT, GC_FUNC, GC_BOX, GC_ACCESSOR };

typedef struct gc_hdr {
    struct gc_hdr *next; /* every cell, in one list, for the sweep */
    uint32_t       size;
    uint8_t        type;
    uint8_t        mark;
    uint16_t       flags;
} gc_hdr;

/* Strings: UTF-8 inside (WTF-8, strictly: a lone surrogate is kept as its
 * three bytes), with the UTF-16 length a script sees. All-ASCII strings -
 * nearly all of them - index by byte; the others keep where the last
 * index fell, so a loop over one does not start from the beginning each
 * time. A concatenation past a few hundred bytes is a rope, flattened
 * when its bytes are first needed: building a page's HTML with += stays
 * linear. */
#define STR_HASHED   1
#define STR_INDEX    2 /* names an array index: str->index */
#define STR_OWNS     4 /* s is a block of its own, not data[] */
#define STR_NOTINDEX 8 /* checked: not an index */

struct js_str {
    gc_hdr   h;
    uint32_t len;   /* bytes */
    uint32_t len16; /* UTF-16 code units */
    uint32_t hash;
    uint32_t index;
    uint8_t  ascii, interned, rope, depth;
    uint32_t c16, cb; /* the last UTF-16 index looked up, and its byte */
    char    *s;       /* flat: the bytes, NUL after them */
    js_str  *left, *right;
    js_str  *inext;   /* the intern table's chain */
    char     data[];
};

struct js_sym {
    gc_hdr  h;
    js_str *desc;       /* or NULL */
    uint8_t registered; /* Symbol.for's */
    uint8_t private_;   /* a class's #name: not seen by reflection */
};

/* A variable an inner function captured. */
typedef struct js_box {
    gc_hdr h;
    jsval  v;
} js_box;

/* A getter and setter pair, as an accessor property's value. */
typedef struct js_acc {
    gc_hdr h;
    jsval  get, set;
} js_acc;

/* -- objects -------------------------------------------------------------------------------------- */

#define P_WRITABLE 1
#define P_ENUM     2
#define P_CONFIG   4
#define P_ACCESSOR 8
#define P_DEFAULT  (P_WRITABLE | P_ENUM | P_CONFIG)
#define P_HIDDEN   (P_WRITABLE | P_CONFIG) /* what built-ins are: not enumerable */

typedef struct {
    jsval    key; /* an interned string or a symbol; JS_HOLE once deleted */
    jsval    val; /* an accessor's: a js_acc cell */
    uint32_t flags;
    uint32_t pad;
} js_prop;

enum {
    C_OBJECT, C_ARRAY, C_FUNCTION, C_CFUNCTION, C_BOUND, C_ERROR, C_BOOLEAN, C_NUMBER, C_STRING, C_SYMBOL,
    C_DATE, C_REGEXP, C_ARGUMENTS, C_MAP, C_SET, C_WEAKMAP, C_WEAKSET, C_PROMISE, C_GENERATOR, C_ITER,
    C_FORIN, C_HOST, C_MATH, C_JSON
};

#define O_EXTENSIBLE 1
#define O_DENSE      2  /* an array whose elements are all in elems */
#define O_CTOR       4  /* may be called with new */
#define O_LAZYFN     8  /* a function whose name, length and prototype are not made yet */
#define O_CLASSCTOR  16 /* a class constructor: calling it without new is an error */
#define O_DERIVED    32 /* a class that extends another */
#define O_ASYNCFN    64

/* What an iterator object walks. */
enum { IT_ARRAY_VALUES, IT_ARRAY_KEYS, IT_ARRAY_ENTRIES, IT_STRING, IT_MAP_KEYS, IT_MAP_VALUES, IT_MAP_ENTRIES,
       IT_SET_VALUES, IT_SET_ENTRIES, IT_REGEXP_ALL, IT_ASYNC_FROM_SYNC };

typedef struct js_map js_map;
typedef struct js_regex js_regex;

typedef struct js_reaction {
    jsval               on_ok, on_err; /* handlers, or undefined */
    jsval               resolve, reject; /* of the promise then() made, or undefined */
    uint8_t             kind;            /* 0 then; 1 an await's resumption */
    js_obj             *gen;             /* for an await: the async function's state */
    struct js_reaction *next;
} js_reaction;

struct js_obj {
    gc_hdr   h;
    uint8_t  cls;
    uint8_t  flags;
    uint16_t pad;
    uint32_t nprops, pcap, ndel;
    js_prop *props;
    int32_t *hidx;  /* a hash index over props, once there are many: -1 empty */
    uint32_t hmask;
    js_obj  *proto;
    jsval   *elems; /* an array's dense part */
    uint32_t len, ecap;
    union {
        struct {
            js_func *f;
            js_box **upv;
            js_obj  *home;   /* for super: the object the method was defined on */
            jsval    fields; /* a class constructor's instance-field initializer */
        } fn;
        struct {
            js_cfunc *fn;
            int32_t   magic;
            int16_t   nargs;
            js_str   *name;
            jsval     data;
        } cf;
        struct {
            jsval  target, this_val;
            jsval *args;
            int    argc;
        } bound;
        jsval  prim;  /* Boolean, Number, String, Symbol wrappers */
        double date;
        struct {
            js_regex *re;
            js_str   *source;
            uint16_t  flags;
        } re;
        js_map *map;
        struct {
            uint8_t      state; /* 0 pending, 1 fulfilled, 2 rejected */
            uint8_t      handled;
            jsval        result;
            js_reaction *reactions, *last;
        } promise;
        struct {
            js_frame *frame;
            uint8_t   state;  /* 0 suspended at start, 1 suspended at a yield, 2 running, 3 done */
            uint8_t   async;  /* an async function's: settles promise */
            jsval     promise, resolve, reject;
        } gen;
        struct {
            jsval    target;
            uint32_t index;
            uint8_t  kind, done;
            jsval    extra; /* matchAll: the string */
        } it;
        struct {
            jsval   *keys;
            uint32_t n, i, cap;
            jsval    obj;
        } forin;
        struct {
            const js_class *cls;
            void           *ptr;
        } host;
    } u;
};

/* -- compiled code -------------------------------------------------------------------------------- */

enum { FK_NORMAL, FK_ARROW, FK_METHOD, FK_GETTER, FK_SETTER, FK_CLASS, FK_DERIVED, FK_SCRIPT, FK_FIELDS };

#define FF_STRICT    1
#define FF_GENERATOR 2
#define FF_ASYNC     4
#define FF_ARGUMENTS 8  /* makes an arguments object at entry */
#define FF_REST      16
#define FF_CTOR      32 /* may be called with new */

typedef struct {
    uint16_t index;
    uint8_t  local; /* 1: the defining frame's slot index; 0: its own upvalue index */
} js_upvdesc;

struct js_func {
    gc_hdr      h;
    uint8_t    *code;
    uint32_t    code_len;
    jsval      *consts;
    uint32_t    nconsts;
    uint32_t   *lines; /* pairs: a pc, and the line from there on */
    uint32_t    nlines;
    js_str     *name, *file;
    uint16_t    nparams, nslots, nstack, ntry, nupv;
    uint8_t     kind, flags;
    js_upvdesc *upv;
    uint32_t    line;
    uint16_t    nargs;      /* the arguments copied into slots 0.. at entry: the parameters before a rest */
    uint16_t    pad16;
};

/* -- frames --------------------------------------------------------------------------------------- */

#define FR_ENTRY     1 /* return to the C that started it */
#define FR_CONSTRUCT 2
#define FR_GEN       4 /* a generator's: kept when it suspends */

typedef struct {
    uint32_t pc;
    uint32_t sp;     /* the stack's depth to go back to */
    uint8_t  finally_; /* a finally's catch-all, which sees a generator's return too */
} js_try;

struct js_frame {
    js_frame      *prev;
    js_obj        *callee;
    js_func       *f;
    const uint8_t *pc;
    jsval         *sp;
    jsval          this_val, new_target;
    jsval         *argv;
    int            argc;
    uint16_t       ntry;
    uint8_t        flags, owns_argv;
    uint8_t        resume_mode; /* how a yield* is resumed: 0 next, 1 throw, 2 return */
    uint8_t        pad8;
    uint32_t       call_pop;    /* the caller's stack slots the call used: dropped at return */
    uint32_t       size;
    js_try        *tries;
    jsval         *stack;
    jsval          slots[];
};

/* -- the realm ------------------------------------------------------------------------------------ */

/* Names the engine itself uses, interned once. */
#define JS_ATOMS(X) \
    X(length) X(prototype) X(constructor) X(name) X(message) X(toString) X(valueOf) X(next) X(done) \
    X(value) X(get) X(set) X(enumerable) X(configurable) X(writable) X(callee) X(caller) X(arguments) \
    X(stack) X(cause) X(errors) X(then) X(catch) X(return) X(throw) X(index) X(input) X(groups) \
    X(lastIndex) X(source) X(flags) X(global) X(ignoreCase) X(multiline) X(sticky) X(unicode) X(dotAll) \
    X(raw) X(toJSON) X(join) X(undefined) X(null) X(true) X(false) X(object) X(boolean) X(number) \
    X(string) X(symbol) X(function) X(default) X(anonymous) X(empty) X(async) X(await) X(yield) X(let) \
    X(static) X(of) X(from) X(eval) X(NaN) X(Infinity) X(hasIndices) X(status) X(reason) X(fulfilled) \
    X(rejected) X(description) X(size) X(add) X(has) X(delete) X(keys) X(values) X(entries) X(globalThis) \
    X(__proto__) X(toISOString) X(fileName) X(lineNumber) X(target) X(apply) X(call) X(bind)

enum {
#define X(n) A_##n,
    JS_ATOMS(X)
#undef X
    A_COUNT
};

enum { S_iterator, S_asyncIterator, S_hasInstance, S_toPrimitive, S_toStringTag, S_species, S_isConcatSpreadable,
       S_match, S_unscopables, S_replace, S_search, S_split, S_matchAll, S_COUNT };

/* The built-in prototypes and constructors a native needs at hand. */
enum {
    PR_OBJECT, PR_FUNCTION, PR_ARRAY, PR_STRING, PR_NUMBER, PR_BOOLEAN, PR_SYMBOL, PR_ERROR, PR_TYPE_ERROR,
    PR_RANGE_ERROR, PR_SYNTAX_ERROR, PR_REFERENCE_ERROR, PR_EVAL_ERROR, PR_URI_ERROR, PR_AGGREGATE_ERROR,
    PR_DATE, PR_REGEXP, PR_MAP, PR_SET, PR_WEAKMAP, PR_WEAKSET, PR_PROMISE, PR_GENERATOR, PR_ITERATOR,
    PR_ARRAY_ITER, PR_STRING_ITER, PR_MAP_ITER, PR_SET_ITER, PR_REGEXP_ITER, PR_GENERATOR_FN, PR_ASYNC_FN,
    PR_ASYNC_GEN, PR_ASYNC_GEN_FN, PR_ASYNC_ITER, PR_ASYNC_FROM_SYNC,
    PR_COUNT
};

enum { E_ERROR, E_TYPE, E_RANGE, E_SYNTAX, E_REFERENCE, E_EVAL, E_URI, E_AGGREGATE, E_COUNT };

/* A microtask. kind 0: fn(arg). kind 1: a promise reaction - fn the
 * handler (or undefined), arg the value it settled with, resolve and reject
 * the promise then() made; or for an await, gen the async function. */
typedef struct {
    jsval   fn, arg, resolve, reject;
    js_obj *gen;
    uint8_t kind, rejected;
} js_job;

#define JS_CLASSES 20

struct js_rt {
    js_host_t host;
    void     *ctx;

    /* The heap (js_rt.c). */
    void    *free_list[JS_CLASSES];
    char    *bump, *bump_end;
    void    *chunks;   /* the host's blocks, for js_rt_free */
    void    *bigs;     /* large blocks, each with a header */
    size_t   used, limit, threshold, since_gc;
    gc_hdr  *cells;
    int      gc_pending, in_gc;
    uint32_t ncells;
    jsval   *gray;
    uint32_t ngray, gray_cap;
    int      gray_overflow;

    /* Interning. */
    js_str **itab;
    uint32_t imask, icount;
    js_str  *atom[A_COUNT];
    js_sym  *sym[S_COUNT];

    /* The realm. */
    js_obj *global, *lex; /* lex: the scripts' top-level let, const and class */
    js_obj *proto[PR_COUNT];
    js_obj *error_ctor[E_COUNT];
    js_obj *array_ctor, *promise_ctor, *object_ctor, *function_ctor;
    js_obj *registry;    /* Symbol.for */
    js_obj *throw_type_error;
    jsval   array_values; /* Array.prototype.values, which arguments objects share */
    jsval   iter_next[2]; /* the array and string iterators' next, for js_fast_iter() */

    /* Running. */
    js_frame *frame;
    jsval     exc;
    int       has_exc;
    int       terminating; /* stopped: unwinding past every catch */
    int       stopped;
    int       dead;        /* out of host memory once: nothing runs again */
    uint64_t  budget, steps;
    int     (*interrupt)(js_rt *rt, void *ctx);
    uint32_t  tick;
    int       cdepth, depth;
    char     *stack_low;   /* below this the C stack is too deep */
    jsval     native_data;
    jsval     new_target;  /* the running native's: undefined unless it was called with new */
    jsval     yield_val;   /* what a frame that just suspended handed out */
    int       suspended;   /* the last run stopped at a yield or an await */
    int       suspend_await; /* ... and it was an await */
    js_box   *genret;      /* thrown through a generator to make it return: see js_vm.c */
    void     *jmp;         /* where out of memory jumps to */

    /* Promise jobs: a ring. */
    js_job  *jobs;
    uint32_t jhead, jtail, jcap;

    /* Roots the host holds, and natives' temporaries. */
    jsval   *roots;
    int      nroots, roots_cap, roots_free;
    jsval   *tmp;
    int      ntmp, tmp_cap;
    void   (*marker)(js_rt *rt, void *ctx);

    uint32_t rnd[4];
    uint64_t time_origin_us;
    js_obj  *unhandled;  /* rejected promises nobody has handled yet: reported after the jobs */
    jsval    join_stack[16]; /* arrays being joined: one that contains itself joins to "" there */
    int      njoin;
    int      inspect_depth;
};

/* -- the heap (js_rt.c) ------------------------------------------------------------------------- */

void *js_malloc(js_rt *rt, size_t n);   /* small: never NULL (see js_rt.c); large: NULL past the limit */
void *js_mallocz(js_rt *rt, size_t n);
void  js_mfree(js_rt *rt, void *p, size_t n);
void *js_mrealloc(js_rt *rt, void *p, size_t old, size_t n);
void *js_cell(js_rt *rt, int type, size_t size); /* zeroed, in the sweep's list */
void  js_gc_safepoint(js_rt *rt);   /* at an instruction boundary: collects if it is due */
void  js_oom(js_rt *rt) __attribute__((noreturn));
void  js_push_tmp(js_rt *rt, jsval v);
void  js_pop_tmp(js_rt *rt, int n);
void  js_mark_frame(js_rt *rt, js_frame *fr);
void  js_free_frame(js_rt *rt, js_frame *fr);

/* -- strings (js_rt.c) ---------------------------------------------------------------------------- */

js_str     *js_str_new(js_rt *rt, const char *s, size_t n);        /* n bytes of UTF-8 */
js_str     *js_str_alloc(js_rt *rt, size_t n);                     /* room for n bytes, to fill */
void        js_str_finish(js_str *s);                              /* after filling: ascii, len16 */
js_str     *js_str_concat(js_rt *rt, js_str *a, js_str *b);
const char *js_str_flat(js_rt *rt, js_str *s);                     /* the bytes of a rope, joined */
js_str     *js_intern(js_rt *rt, const char *s, size_t n);
js_str     *js_intern_str(js_rt *rt, js_str *s);
js_str     *js_atom_cstr(js_rt *rt, const char *s);
uint32_t    js_str_hash(js_rt *rt, js_str *s);
int         js_str_eq(js_rt *rt, js_str *a, js_str *b);
int         js_str_cmp(js_rt *rt, js_str *a, js_str *b);
int         js_str_is_index(js_rt *rt, js_str *s, uint32_t *idx);
uint32_t    js_str_byte_at(js_rt *rt, js_str *s, uint32_t i16); /* the byte UTF-16 index i16 starts at */
uint32_t    js_str_index16(js_rt *rt, js_str *s, uint32_t b);   /* the UTF-16 index of byte b */
int         js_str_unit(js_rt *rt, js_str *s, uint32_t i16);      /* the code unit at i16, or -1 */
js_str     *js_str_sub(js_rt *rt, js_str *s, uint32_t from16, uint32_t to16);
uint32_t    js_utf8_decode(const char *s, uint32_t n, uint32_t *i); /* a code point, WTF-8 */
int         js_utf8_put(char *o, uint32_t cp);
js_str     *js_str_from_units(js_rt *rt, const uint16_t *u, size_t n);
jsval       js_str_val(js_rt *rt, const char *s);
#define ATOM(rt, n) MK_STR((rt)->atom[A_##n])
#define SYM(rt, n) MK_SYM((rt)->sym[S_##n])

/* A growing buffer, on the engine's heap. */
typedef struct {
    js_rt *rt;
    char  *p;
    size_t n, cap;
    int    failed;
} js_buf;

void    js_buf_init(js_buf *b, js_rt *rt);
void    js_buf_put(js_buf *b, const char *s, size_t n);
void    js_buf_putc(js_buf *b, char c);
void    js_buf_puts(js_buf *b, const char *s);
void    js_buf_printf(js_buf *b, const char *fmt, ...);
void    js_buf_str(js_buf *b, js_str *s);
void    js_buf_cp(js_buf *b, uint32_t cp);
js_str *js_buf_done(js_buf *b);  /* a string of it, and the buffer freed */
void    js_buf_free(js_buf *b);
int     js_vsnprintf(char *out, size_t cap, const char *fmt, va_list ap);
int     js_snprintf(char *out, size_t cap, const char *fmt, ...);

/* -- objects (js_obj.c) ------------------------------------------------------------------------- */

js_obj  *js_obj_new(js_rt *rt, int cls, js_obj *proto);
js_obj  *js_array_new(js_rt *rt, uint32_t len);
js_prop *js_own(js_rt *rt, js_obj *o, jsval key);
int      js_define(js_rt *rt, js_obj *o, jsval key, jsval v, uint32_t flags);  /* -1 threw */
void     js_define_raw(js_rt *rt, js_obj *o, jsval key, jsval v, uint32_t flags);
int      js_define_accessor(js_rt *rt, js_obj *o, jsval key, jsval get, jsval set, uint32_t flags);
jsval    js_getv(js_rt *rt, jsval obj, jsval key);            /* JS_EXCEPTION if it threw */
jsval    js_get_this(js_rt *rt, jsval obj, jsval key, jsval this_val);
jsval    js_get_atom(js_rt *rt, jsval obj, int atom);
int      js_setv(js_rt *rt, jsval obj, jsval key, jsval v, int strict); /* -1 threw */
int      js_set_this(js_rt *rt, jsval obj, jsval key, jsval v, jsval this_val, int strict);
int      js_hasv(js_rt *rt, jsval obj, jsval key);            /* -1 threw */
int      js_deletev(js_rt *rt, jsval obj, jsval key, int strict);
jsval    js_get_elem(js_rt *rt, jsval obj, jsval key);
int      js_set_elem(js_rt *rt, jsval obj, jsval key, jsval v, int strict);
jsval    js_to_key(js_rt *rt, jsval v);                       /* an atom or a symbol, or JS_EXCEPTION */
jsval    js_index_key(js_rt *rt, uint32_t i);
int      js_array_push(js_rt *rt, js_obj *a, jsval v);
int      js_array_set_length(js_rt *rt, js_obj *a, uint32_t n);
void     js_array_make_sparse(js_rt *rt, js_obj *a);
int      js_array_ensure(js_rt *rt, js_obj *a, uint32_t cap);
jsval    js_own_keys(js_rt *rt, js_obj *o, int strings, int symbols, int only_enum); /* an array */
int      js_get_length(js_rt *rt, jsval obj, double *out);
void     js_prop_delete(js_rt *rt, js_obj *o, js_prop *p);
int      js_prototype_set(js_rt *rt, js_obj *o, js_obj *proto); /* 0 if it would make a cycle */
void     js_lazy_fn(js_rt *rt, js_obj *o);

jsval    js_to_primitive(js_rt *rt, jsval v, int hint);   /* hint 0 default, 1 number, 2 string */
jsval    js_tostr(js_rt *rt, jsval v);                    /* a string, or JS_EXCEPTION */
js_str  *js_tostr_s(js_rt *rt, jsval v);                  /* NULL if it threw */
int      js_tonum(js_rt *rt, jsval v, double *out);       /* -1 threw */
jsval    js_tonumeric(js_rt *rt, jsval v);
jsval    js_toobj(js_rt *rt, jsval v);
int      js_toint32(js_rt *rt, jsval v, int32_t *out);
int      js_touint32(js_rt *rt, jsval v, uint32_t *out);
int      js_tointeger(js_rt *rt, jsval v, double *out);   /* ToIntegerOrInfinity */
int32_t  js_d2i32(double d);
int      js_strict_eq(js_rt *rt, jsval a, jsval b);
int      js_loose_eq(js_rt *rt, jsval a, jsval b);        /* -1 threw */
int      js_same_value(js_rt *rt, jsval a, jsval b, int zero);
jsval    js_typeof(js_rt *rt, jsval v);
int      js_callable(jsval v);
int      js_is_ctor(jsval v);
js_str  *js_num_to_str(js_rt *rt, double d);
jsval    js_class_name(js_rt *rt, jsval v);   /* for "[object X]" */
int      js_is_array_v(jsval v);

/* -- errors -------------------------------------------------------------------------------------- */

jsval js_throw_err(js_rt *rt, int type, const char *fmt, ...);
jsval js_make_error(js_rt *rt, int type, js_str *msg);
void  js_error_stack(js_rt *rt, js_obj *err);
/* A value for messages: "undefined", 'abc', the function's name. */
void  js_value_brief(js_rt *rt, jsval v, char *out, size_t cap);
const char *js_cstr(js_rt *rt, jsval v);  /* a string value's bytes, or "" */

/* -- the interpreter (js_vm.c) ------------------------------------------------------------------- */

jsval js_call_v(js_rt *rt, jsval f, jsval this_val, int argc, jsval *argv);
jsval js_construct_v(js_rt *rt, jsval f, int argc, jsval *argv, jsval new_target);
jsval js_run_script(js_rt *rt, js_func *f);
jsval js_closure(js_rt *rt, js_func *f, js_frame *parent, js_obj *home);
jsval js_gen_resume(js_rt *rt, js_obj *gen, jsval v, int mode); /* mode 0 next, 1 throw, 2 return */
void  js_async_start(js_rt *rt, js_obj *gen);
int   js_line_of(js_func *f, const uint8_t *pc);
int   js_check_stack(js_rt *rt);           /* 0 if the C stack is too deep: RangeError thrown */
jsval js_iter_get(js_rt *rt, jsval obj, jsval *next_out, int async_); /* an iterator object */
int   js_iter_step(js_rt *rt, jsval it, jsval next, jsval *value);   /* 1 value, 0 done, -1 threw */
void  js_iter_close(js_rt *rt, jsval it);
jsval js_create_iter_result(js_rt *rt, jsval v, int done);

/* -- compiling (js_parse.c, js_compile.c) -------------------------------------------------------- */

/* A script to a function, or NULL with a SyntaxError pending. */
js_func *js_compile(js_rt *rt, const char *src, size_t len, const char *file, int is_eval);
/* new Function(params..., body). */
jsval    js_compile_function(js_rt *rt, const char *params, size_t plen, const char *body, size_t blen,
                             int kind);

/* -- numbers (js_num.c) --------------------------------------------------------------------------- */

int    js_dtoa_short(double d, char *out);        /* shortest round trip, as JS prints it */
int    js_dtoa_fixed(double d, int digits, char *out);
int    js_dtoa_prec(double d, int prec, char *out);
int    js_dtoa_exp(double d, int digits, char *out); /* digits < 0: as many as needed */
int    js_dtoa_radix(double d, int radix, char *out);
double js_strtod(const char *s, size_t n, size_t *used);
double js_str_to_number(const char *s, size_t n);   /* Number("..."): NaN if not all of it */
double js_floor(double x);
double js_ceil(double x);
double js_trunc(double x);
double js_fmod(double x, double y);
double js_sqrt(double x);
double js_exp(double x);
double js_log(double x);
double js_pow(double x, double y);
double js_sin(double x);
double js_cos(double x);
double js_tan(double x);
double js_atan(double x);
double js_atan2(double y, double x);
double js_asin(double x);
double js_acos(double x);
double js_round(double x);
static inline int js_isnan(double d) { return d != d; }
static inline int js_isinf(double d) { return d == 1.0 / 0.0 || d == -1.0 / 0.0; }
#define JS_NAN (0.0 / 0.0)
#define JS_INF (1.0 / 0.0)

/* -- the library (js_lib_*.c) ------------------------------------------------------------------- */

jsval js_cfn(js_rt *rt, const char *name, js_cfunc *fn, int nargs, int magic);
void  js_method(js_rt *rt, js_obj *o, const char *name, js_cfunc *fn, int nargs, int magic);
void  js_method_sym(js_rt *rt, js_obj *o, int sym, const char *name, js_cfunc *fn, int nargs, int magic);
void  js_getter(js_rt *rt, js_obj *o, const char *name, js_cfunc *fn, int magic);
js_obj *js_ctor(js_rt *rt, const char *name, js_cfunc *fn, int nargs, js_obj *proto, int magic);
jsval js_arg(int argc, jsval *argv, int i);
js_obj *js_this_obj(js_rt *rt, jsval this_val, int cls, const char *what); /* NULL: TypeError thrown */
js_obj *js_proto_from_ctor(js_rt *rt, jsval new_target, int fallback);

void js_init_core(js_rt *rt);    /* Object, Function, Symbol, Boolean, Error, globals, Reflect */
void js_init_array(js_rt *rt);
void js_init_string(js_rt *rt);
void js_init_number(js_rt *rt);  /* Number, Math */
void js_init_json(js_rt *rt);
void js_init_date(js_rt *rt);
void js_init_regexp(js_rt *rt);
void js_init_collections(js_rt *rt);
void js_init_promise(js_rt *rt);
void js_init_iter(js_rt *rt);    /* iterators, generators */

void   js_enqueue(js_rt *rt, jsval fn, jsval arg, jsval arg2);
void   js_promise_resolve_v(js_rt *rt, js_obj *p, jsval v);
void   js_promise_reject_v(js_rt *rt, js_obj *p, jsval v);
jsval  js_promise_new(js_rt *rt, js_obj **out);
jsval  js_promise_resolve_static(js_rt *rt, jsval v);
void   js_promise_then_internal(js_rt *rt, js_obj *p, jsval on_ok, jsval on_err, jsval resolve, jsval reject,
                                js_obj *gen);
void   js_promise_mark(js_rt *rt, js_obj *p);
void   js_promise_free(js_rt *rt, js_obj *p);
void   js_map_mark(js_rt *rt, js_map *m);
void   js_map_free(js_rt *rt, js_map *m);
jsval  js_regexp_create(js_rt *rt, js_str *source, js_str *flags);
void   js_regex_free(js_rt *rt, js_regex *re);
jsval  js_date_to_iso(js_rt *rt, double t);
jsval  js_inspect_v(js_rt *rt, jsval v, int depth);
jsval  js_json_stringify_v(js_rt *rt, jsval v, jsval replacer, jsval space);
jsval  js_array_from_list(js_rt *rt, jsval *v, uint32_t n);
jsval  js_regexp_exec(js_rt *rt, jsval re, js_str *s);

#endif /* NYRF_JS_INT_H */
