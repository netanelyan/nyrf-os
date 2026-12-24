/* nyrf's JavaScript engine (kernel/js/): the interface its two hosts use -
 * the browser's page scripts (kernel/web/dom.c) and the js command
 * (userland/bin/js.c). The same files compile into both, so nothing here
 * names the kernel: memory, time and output come through js_host_t.
 *
 * A js_rt is one realm: its own heap, global object, built-ins and queue of
 * promise jobs. Everything a script makes lives on that heap, and
 * js_rt_free() gives all of it back at once - a page's scripts go with the
 * page, however much they leaked.
 *
 * Values are 64 bits, NaN-boxed: a double as it is, anything else in the
 * payload of a NaN no arithmetic produces. They are only valid while the
 * realm's collector can see them: on the engine's own stacks, in properties
 * of reachable objects, or held with js_root() by the host. A native
 * function's arguments are safe for as long as it runs; a value it makes
 * and keeps across a call back into JavaScript must be rooted.
 *
 * Doubles appear in this interface, so only code compiled with SSE (the
 * engine, dom.c, and programs) may include it; see the Makefile. */
#ifndef NYRF_JS_H
#define NYRF_JS_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef uint64_t      jsval;
typedef struct js_rt  js_rt;

/* -- the host -------------------------------------------------------------------------------------- */

#define JS_LOG    0
#define JS_INFO   1
#define JS_WARN   2
#define JS_ERROR  3
#define JS_DEBUG  4

typedef struct {
    void    *(*alloc)(size_t n);              /* NULL when out of memory */
    void     (*free)(void *p);
    uint64_t (*now_ms)(void);                 /* the wall clock, ms since 1970, UTC */
    uint64_t (*mono_us)(void);                /* a monotonic clock, for budgets and performance.now() */
    int      (*tz_minutes)(void);             /* local time minus UTC */
    void     (*print)(void *ctx, int level, const char *s, size_t n); /* console.*, one line without '\n' */
    uint32_t (*random)(void);                 /* any 32 bits; seeded by the host */
    size_t   stack_size;                      /* of the C stack the engine runs on: what it may use, about */
} js_host_t;

/* -- realms ---------------------------------------------------------------------------------------- */

/* A realm with the built-ins: NULL if there was no memory. heap_limit is
 * the most its heap may hold (0: 256 MiB); past it a script is stopped. */
js_rt *js_rt_new(const js_host_t *host, void *ctx, size_t heap_limit);
void   js_rt_free(js_rt *rt);
void  *js_rt_ctx(js_rt *rt);
size_t js_heap_used(js_rt *rt);

/* Called every few thousand instructions while a script runs: nonzero
 * stops it, uncatchably - the way a runaway script is ended, and the way the
 * page's task hands the document to the desktop for a moment. */
void js_set_interrupt(js_rt *rt, int (*cb)(js_rt *rt, void *ctx));
/* The instructions a script may run before it is stopped; 0: no limit. The
 * count starts again with each js_eval(), js_call() from the host and
 * js_run_jobs(). */
void js_set_budget(js_rt *rt, uint64_t instructions);
/* 1 if the last run was stopped by the budget or the interrupt. */
int  js_was_stopped(js_rt *rt);

/* Runs a script in the global scope. 0 and its completion value, or -1 and
 * the exception (js_exception). */
int   js_eval(js_rt *rt, const char *src, size_t len, const char *file, jsval *result);
/* Promise reactions and queueMicrotask's: until none are left. */
void  js_run_jobs(js_rt *rt);
int   js_jobs_pending(js_rt *rt);
jsval js_exception(js_rt *rt);    /* the pending one, cleared */
/* An exception as text, with its stack: "TypeError: x is not a function\n    at f (page.js:3)". */
void  js_describe(js_rt *rt, jsval exc, char *out, size_t cap);

/* -- values ---------------------------------------------------------------------------------------- */

#define JS_TAG_OBJECT  0xFFF9u
#define JS_TAG_STRING  0xFFFAu
#define JS_TAG_SYMBOL  0xFFFBu
#define JS_TAG_SPECIAL 0xFFFCu
#define JS_TAG_CELL    0xFFFDu /* engine-internal: never visible to a script */

#define JS_SPECIAL(n)  (((uint64_t)JS_TAG_SPECIAL << 48) | (n))
#define JS_UNDEFINED   JS_SPECIAL(0)
#define JS_NULL        JS_SPECIAL(1)
#define JS_FALSE       JS_SPECIAL(2)
#define JS_TRUE        JS_SPECIAL(3)
#define JS_HOLE        JS_SPECIAL(4) /* an array's missing element; a deleted property */
#define JS_UNINIT      JS_SPECIAL(5) /* a let before its declaration ran */
#define JS_EXCEPTION   JS_SPECIAL(6) /* returned by a native that threw: the value is pending */

static inline uint32_t js_tag(jsval v)          { return (uint32_t)(v >> 48); }
static inline int      js_is_number(jsval v)    { return js_tag(v) < 0xFFF9u; }
static inline int      js_is_object(jsval v)    { return js_tag(v) == JS_TAG_OBJECT; }
static inline int      js_is_string(jsval v)    { return js_tag(v) == JS_TAG_STRING; }
static inline int      js_is_symbol(jsval v)    { return js_tag(v) == JS_TAG_SYMBOL; }
static inline int      js_is_undefined(jsval v) { return v == JS_UNDEFINED; }
static inline int      js_is_null(jsval v)      { return v == JS_NULL; }
static inline int      js_is_nullish(jsval v)   { return v == JS_UNDEFINED || v == JS_NULL; }
static inline int      js_is_bool(jsval v)      { return v == JS_TRUE || v == JS_FALSE; }
static inline jsval    js_bool(int b)           { return b ? JS_TRUE : JS_FALSE; }

static inline double js_num(jsval v)
{
    union {
        jsval  v;
        double d;
    } u = { v };
    return u.d;
}

static inline jsval js_number(double d)
{
    union {
        double d;
        jsval  v;
    } u = { d };
    /* Every NaN as the one NaN: a NaN's payload could otherwise look like a tag. */
    return d != d ? 0x7FF8000000000000ull : u.v;
}

/* -- strings ---------------------------------------------------------------------------------------- */

jsval js_string(js_rt *rt, const char *s, size_t n);   /* UTF-8; JS_EXCEPTION if out of memory */
jsval js_cstring(js_rt *rt, const char *s);
jsval js_stringf(js_rt *rt, const char *fmt, ...);
/* The bytes of a string value, flattened, NUL-terminated: valid until the
 * next allocation could collect it (keep the value rooted or reachable). */
const char *js_string_bytes(js_rt *rt, jsval s, size_t *len);
/* Any value as text (ToString), copied into buf: its length, or -1 if
 * converting threw. */
int   js_to_cstr(js_rt *rt, jsval v, char *buf, size_t cap);
jsval js_to_string(js_rt *rt, jsval v);                /* a string value, or JS_EXCEPTION */
int   js_to_number(js_rt *rt, jsval v, double *out);   /* 0, or -1 if it threw */
int   js_to_int32(js_rt *rt, jsval v, int32_t *out);
int   js_truthy(jsval v);

/* -- objects ----------------------------------------------------------------------------------------- */

typedef jsval js_cfunc(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic);

/* A class of objects the host makes: the engine keeps ptr for it, calls
 * mark (to show the collector what ptr holds) and finalize (when the
 * object is collected), and asks get/set/has/del/keys first for any own
 * property - how style, dataset and localStorage answer every name. Each
 * hook may be NULL; get, set and del return 1 if they handled the name.
 * keys calls add for each name it has. */
typedef struct js_class {
    const char *name;
    void (*mark)(js_rt *rt, void *ptr);
    void (*finalize)(js_rt *rt, void *ptr);
    int  (*get)(js_rt *rt, void *ptr, const char *name, jsval *out);
    int  (*set)(js_rt *rt, void *ptr, const char *name, jsval v);
    int  (*del)(js_rt *rt, void *ptr, const char *name);
    void (*keys)(js_rt *rt, void *ptr, void (*add)(js_rt *rt, void *cx, const char *name), void *cx);
} js_class;

jsval js_global(js_rt *rt);
jsval js_new_object(js_rt *rt);                       /* {} */
jsval js_new_object_proto(js_rt *rt, jsval proto);    /* Object.create(proto) */
jsval js_new_array(js_rt *rt, uint32_t len);
jsval js_new_host(js_rt *rt, const js_class *cls, void *ptr, jsval proto);
void *js_host_ptr(jsval obj, const js_class *cls);    /* NULL if obj is not one of cls */
jsval js_new_function(js_rt *rt, const char *name, js_cfunc *fn, int nargs, int magic);
jsval js_new_error(js_rt *rt, const char *type, const char *msg); /* "TypeError", ... */
int   js_is_function(jsval v);
int   js_is_array(jsval v);
int   js_instanceof(js_rt *rt, jsval v, jsval ctor);  /* 1, 0, or -1 if it threw */

jsval js_get(js_rt *rt, jsval obj, const char *name); /* JS_EXCEPTION if a getter threw */
jsval js_get_index(js_rt *rt, jsval obj, uint32_t i);
int   js_set(js_rt *rt, jsval obj, const char *name, jsval v); /* 0, or -1 if it threw */
int   js_set_index(js_rt *rt, jsval obj, uint32_t i, jsval v);
int   js_delete(js_rt *rt, jsval obj, const char *name);
uint32_t js_length(js_rt *rt, jsval obj);
/* Own enumerable string keys, as Object.keys gives them: a new array. */
jsval js_keys(js_rt *rt, jsval obj);

/* Properties of the host's objects, not enumerable, as built-ins are. */
void js_def_func(js_rt *rt, jsval obj, const char *name, js_cfunc *fn, int nargs, int magic);
void js_def_value(js_rt *rt, jsval obj, const char *name, jsval v);
void js_def_accessor(js_rt *rt, jsval obj, const char *name, js_cfunc *get, js_cfunc *set, int magic);
/* A native function's own data: a value kept with it (js_func_data). */
jsval js_new_closure(js_rt *rt, const char *name, js_cfunc *fn, int nargs, int magic, jsval data);
jsval js_func_data(js_rt *rt);                         /* the running native's data */

/* f(this, args...): 0 and the result, or -1 with the exception pending. */
int   js_call(js_rt *rt, jsval f, jsval this_val, int argc, jsval *argv, jsval *result);
/* new f(args...). */
int   js_construct(js_rt *rt, jsval f, int argc, jsval *argv, jsval *result);

/* Throwing, from a native: returns JS_EXCEPTION, which the native returns. */
jsval js_throw(js_rt *rt, jsval exc);
jsval js_throw_type(js_rt *rt, const char *fmt, ...);
jsval js_throw_range(js_rt *rt, const char *fmt, ...);

/* Text in and out. */
jsval js_json_parse(js_rt *rt, const char *s, size_t n);   /* JS_EXCEPTION on bad JSON */
jsval js_json_stringify(js_rt *rt, jsval v);               /* a string, undefined, or JS_EXCEPTION */
/* A value for console.log: strings as they are, the rest as a REPL shows them. */
jsval js_inspect(js_rt *rt, jsval v);

/* Promises the host settles - fetch()'s, for one. */
jsval js_new_promise(js_rt *rt, jsval *resolve, jsval *reject);

/* -- the collector ------------------------------------------------------------------------------------- */

/* Values the host keeps outside the engine's heap: listeners, timers'
 * callbacks. js_root() returns a handle for js_unroot(), or -1. */
int   js_root(js_rt *rt, jsval v);
void  js_unroot(js_rt *rt, int handle);
jsval js_rooted(js_rt *rt, int handle);
/* For a host's mark hook, and for its own structures (js_set_marker). */
void  js_mark(js_rt *rt, jsval v);
void  js_set_marker(js_rt *rt, void (*mark)(js_rt *rt, void *ctx));
void  js_gc(js_rt *rt);

#endif /* NYRF_JS_H */
