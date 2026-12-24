/* nyrf's Python: the object model every file of the interpreter shares.
 *
 * A value (V) is a pointer to an object, or a small integer: when its
 * lowest bit is set the other 63 bits are the number, so the integers a
 * program counts with cost no allocation at all. Every object starts with
 * the collector's header and its type; objects live on the collected heap
 * of userland/lang/gc.h, which finds them from the interpreter's roots,
 * from the frames, and conservatively from the C stack - so C code here
 * holds objects in local variables freely and never counts references.
 *
 * A type is a table of C functions (slots) for what the language does to
 * its values: repr, hash, comparison, calls, iteration, indexing, the
 * arithmetic operators, attribute access, descriptors. Built-in types fill
 * them in C; a class written in Python gets slots that look the matching
 * dunder method up (__repr__, __eq__, __add__, ...). Built-in types also
 * put their slots in their dict as methods, so super().__getitem__(k) in
 * a subclass of dict reaches dict's own.
 *
 * Errors are CPython's way: a function that fails sets the current
 * exception (py_raise) and returns NULL, or -1 where it returns an int.
 * The caller passes it on until a handler takes it. */
#ifndef PY_H
#define PY_H

#include "../lang/dtoa.h"
#include "../lang/gc.h"
#include "../lang/plat.h"

typedef struct Obj  Obj;
typedef struct Type Type;
typedef Obj        *V;

struct Obj {
    gc_hdr_t gc;
    Type    *type;
};

/* -- small integers, in the value itself -- */
#define IS_SMALL(v)   (((uintptr_t)(v)) & 1)
#define SMALL(v)      ((int64_t)(intptr_t)(v) >> 1)
#define MKSMALL(i)    ((V)(intptr_t)(((uint64_t)(int64_t)(i) << 1) | 1))
#define SMALL_LIMIT   ((int64_t)1 << 62)
#define FITS_SMALL(i) ((i) >= -SMALL_LIMIT && (i) < SMALL_LIMIT)

#define TYPE(v) (IS_SMALL(v) ? &IntType : ((Obj *)(v))->type)

/* -- slots -- */
enum { CMP_LT, CMP_LE, CMP_EQ, CMP_NE, CMP_GT, CMP_GE };
enum {
    OP_ADD, OP_SUB, OP_MUL, OP_MATMUL, OP_TRUEDIV, OP_FLOORDIV, OP_MOD, OP_POW,
    OP_LSHIFT, OP_RSHIFT, OP_AND, OP_OR, OP_XOR, NBINOPS
};
enum { UN_NEG, UN_POS, UN_INVERT };

#define TF_HEAP     0x01 /* a class written in Python */
#define TF_BASETYPE 0x02 /* can be subclassed */
#define TF_VALUE    0x04 /* instances of subclasses keep a value of this type in Instance.base */
#define TF_EXC      0x08 /* BaseException and its subclasses */
#define TF_ABSTRACT 0x10 /* cannot be instantiated directly */
#define TF_GETATTRIBUTE 0x20 /* a class with its own __getattribute__ */

typedef V (*cfunc_t)(int argc, V *argv, V kw); /* kw: NULL or a dict */

struct Type {
    Obj         hdr;
    const char *name;
    Type       *base;
    V           bases; /* tuple */
    V           mro;   /* tuple */
    V           dict;  /* dict */
    V           name_str;
    V           qualname;
    V           module;
    uint32_t    flags;
    size_t      size;  /* what gc_new is asked for an instance */
    Type       *solid; /* the built-in type whose layout instances have */
    int         dictoffset; /* where an instance keeps its attribute dict, 0 if none */

    V       (*repr)(V);
    V       (*str)(V);
    int64_t (*hash)(V);             /* -1: an error */
    V       (*richcmp)(V, V, int);  /* NotImplemented if it cannot */
    V       (*getattr)(V, V);
    int     (*setattr)(V, V, V);    /* value NULL: delete */
    V       (*call)(V, int, V *, V);
    V       (*iter)(V);
    V       (*next)(V);             /* NULL without an exception: no more */
    int64_t (*len)(V);              /* -1: an error */
    V       (*getitem)(V, V);
    int     (*setitem)(V, V, V);    /* value NULL: delete */
    int     (*contains)(V, V);      /* -1: an error */
    int     (*truth)(V);            /* -1: an error */
    V       (*binop)(V, V, int);    /* either side may be this type's */
    V       (*unop)(V, int);
    V       (*descr_get)(V, V, V);  /* descriptor, instance (NULL from the class), type */
    int     (*descr_set)(V, V, V);  /* descriptor, instance, value (NULL: delete) */
    V       (*new_)(Type *, int, V *, V);
    void    (*trace)(V);
    void    (*finalize)(V);
};

/* -- the objects -- */

typedef struct {
    Obj hdr;
    V   dict; /* NULL until an attribute is set */
    V   base; /* the built-in value, for subclasses of TF_VALUE types */
} Instance;

typedef struct {
    Obj     hdr;
    int     sign; /* -1, 1 (zero is a small int) */
    int     n;
    uint32_t d[];
} BigInt;

typedef struct {
    Obj    hdr;
    double v;
} Float;

typedef struct {
    Obj      hdr;
    int64_t  len;    /* bytes */
    int64_t  nchars; /* code points */
    uint64_t hash;   /* 0 until worked out */
    uint8_t  ascii;
    uint8_t  interned;
    char     s[];    /* len bytes and a NUL */
} Str;

typedef struct {
    Obj      hdr;
    int64_t  len;
    uint64_t hash;
    uint8_t  s[];
} Bytes;

typedef struct {
    Obj     hdr;
    int64_t len, cap;
    uint8_t *s;
} ByteArray;

typedef struct {
    Obj     hdr;
    int64_t n, cap;
    V      *items;
} List;

typedef struct {
    Obj      hdr;
    int64_t  n;
    uint64_t hash;
    V        items[];
} Tuple;

typedef struct {
    uint64_t hash;
    V        key, value; /* key NULL: deleted */
} DictEntry;

typedef struct {
    Obj        hdr;
    int64_t    used;    /* live entries */
    int64_t    nent;    /* entries made, deleted ones included */
    int64_t    cap;     /* room in entries */
    int64_t    mask;    /* the index table has mask + 1 slots */
    int32_t   *index;   /* -1 empty, -2 deleted, else an entry */
    DictEntry *entries;
    uint64_t   version;
    V          missing; /* defaultdict's factory, or NULL */
} Dict;

typedef struct {
    V        key;     /* NULL empty, DUMMY deleted */
    uint64_t hash;
} SetEntry;

typedef struct {
    Obj       hdr;
    int64_t   used, fill, mask;
    SetEntry *table;
    uint64_t  hash; /* frozenset */
} Set;

typedef struct {
    Obj     hdr;
    int64_t start, stop, step, len;
} Range;

typedef struct {
    Obj hdr;
    V   start, stop, step;
} Slice;

typedef struct {
    Obj hdr;
    V   v; /* NULL: empty */
} Cell;

typedef struct Code {
    Obj       hdr;
    uint32_t *code;  /* op | arg << 8 */
    uint32_t *lines; /* the line of each instruction */
    int       ncode;
    V         consts;    /* tuple */
    V         names;     /* tuple of str */
    V         varnames;  /* tuple of str: the locals, parameters first */
    V         cellvars;  /* tuple of str */
    V         freevars;  /* tuple of str */
    int       argcount, kwonlycount, flags;
    int       nlocals, ncells, nfree, stacksize, maxblocks;
    int      *cell2arg;  /* per cell: the parameter it starts as, or -1 */
    V         name, qualname, filename;
    V         source;    /* the module's text, for tracebacks */
    int       firstline;
    struct Frame *spare; /* a frame to use again */
} Code;

#define CO_VARARGS   0x01
#define CO_VARKW     0x02
#define CO_GENERATOR 0x04
#define CO_NOFREE    0x08
#define CO_MODULE    0x10 /* module or class body: names in a dict */
#define CO_CLASS     0x20
#define CO_HASDOC    0x40 /* consts[0] is the docstring */

typedef struct {
    Obj   hdr;
    Code *code;
    V     globals;
    V     builtins;
    V     defaults;   /* tuple or NULL */
    V     kwdefaults; /* dict or NULL */
    V     closure;    /* tuple of cells or NULL */
    V     name, qualname, doc, module;
    V     dict;
    V     annotations;
} Func;

typedef struct {
    Obj hdr;
    V   func, self;
} Method;

typedef struct {
    Obj         hdr;
    const char *name;
    cfunc_t     fn;
    V           self;   /* bound to (a module, or an object) or NULL */
    V           name_str;
    int         flags;
} CFunc;

#define CF_METHOD 0x01 /* argv[0] is self */
#define CF_CLASS  0x02 /* a classmethod: argv[0] is the type */
#define CF_STATIC 0x04

typedef struct {
    Obj         hdr;
    Type       *owner;
    const char *name;
    cfunc_t     fn;
    int         flags;
} MethodDescr;

typedef struct {
    Obj  hdr;
    V    fget, fset, fdel, doc;
} Property;

typedef struct {
    Obj  hdr;
    V    func;
} ClassMethod; /* and StaticMethod */

typedef struct {
    Obj         hdr;
    Type       *owner;
    const char *name;
    V (*get)(V);
    int (*set)(V, V);
} GetSet;

typedef struct {
    Obj   hdr;
    Type *type;
    V     obj;
    Type *objtype;
} Super;

typedef struct {
    Obj hdr;
    V   dict;
    V   name;
} Module;

typedef struct {
    Obj   hdr;
    V     dict;
    V     base;
    V     args;     /* tuple */
    V     tb;       /* list of (code, line) pairs, innermost first */
    V     cause, context;
    int   suppress_context;
} Exc;

typedef enum { B_EXCEPT, B_FINALLY, B_HANDLER, B_WITH } BlockKind;

typedef struct {
    int       kind;
    int       level;    /* value stack depth to go back to */
    uint32_t  handler;  /* where to go */
    V         saved;    /* B_HANDLER: the exception that was being handled */
} Block;

typedef struct Frame {
    Obj           hdr;
    struct Frame *back;
    Code         *code;
    Func         *func;
    V             globals, builtins;
    V             locals;   /* dict, for module and class bodies */
    V            *sp;
    uint32_t      ip;
    int           nblocks;
    int           line;     /* set as an exception leaves */
    V             gen;
    Block        *blocks;   /* code->maxblocks of them, after the values */
    V            *stack;
    V             fast[];   /* nlocals, then the cells, then the stack */
} Frame;

typedef struct {
    Obj    hdr;
    Frame *frame;
    V      name, qualname;
    int    running, done;
} Gen;

typedef struct {
    Obj hdr;
    V   seq;
    int64_t i;
} SeqIter;

/* -- the running program -- */
typedef struct {
    Frame *frame;      /* the innermost */
    V      exc;        /* being raised now, or NULL */
    V      handled;    /* being handled (sys.exc_info), or NULL */
    int    depth, limit;
    int    cdepth;
    volatile int pending_memory;
} ThreadState;

extern ThreadState ts;

/* -- the types -- */
extern Type TypeType, ObjectType, NoneType, NotImplType, EllipsisType, BoolType, IntType, FloatType, StrType,
    BytesType, ByteArrayType, ListType, TupleType, DictType, SetType, FrozenSetType, RangeType, SliceType,
    CellType, CodeType, FuncType, MethodType, CFuncType, MethodDescrType, PropertyType, ClassMethodType,
    StaticMethodType, GetSetType, SuperType, ModuleType, GenType, FrameType, SeqIterType, ListIterType,
    TupleIterType, RangeIterType, StrIterType, DictIterType, SetIterType, DictViewType, CallIterType,
    EnumerateType, ZipType, MapType, FilterType, ReversedType, FileType, BaseExceptionType, NullType;

/* The exceptions, each a Type. */
extern Type *Exc_BaseException, *Exc_Exception, *Exc_SystemExit, *Exc_KeyboardInterrupt, *Exc_GeneratorExit,
    *Exc_StopIteration, *Exc_ArithmeticError, *Exc_ZeroDivisionError, *Exc_OverflowError, *Exc_AssertionError,
    *Exc_AttributeError, *Exc_EOFError, *Exc_ImportError, *Exc_ModuleNotFoundError, *Exc_LookupError,
    *Exc_IndexError, *Exc_KeyError, *Exc_MemoryError, *Exc_NameError, *Exc_UnboundLocalError, *Exc_OSError,
    *Exc_FileNotFoundError, *Exc_FileExistsError, *Exc_IsADirectoryError, *Exc_NotADirectoryError,
    *Exc_PermissionError, *Exc_RuntimeError, *Exc_NotImplementedError, *Exc_RecursionError, *Exc_SyntaxError,
    *Exc_IndentationError, *Exc_SystemError, *Exc_TypeError, *Exc_ValueError, *Exc_UnicodeError,
    *Exc_UnicodeDecodeError, *Exc_UnicodeEncodeError, *Exc_Warning, *Exc_DeprecationWarning,
    *Exc_UserWarning, *Exc_RuntimeWarning, *Exc_StopAsyncIteration, *Exc_TimeoutError, *Exc_ConnectionError,
    *Exc_ChildProcessError, *Exc_BufferError, *Exc_FloatingPointError, *Exc_ReferenceError, *Exc_TabError;

/* -- singletons -- */
extern Obj NoneObj, TrueObj, FalseObj, NotImplObj, EllipsisObj;
#define None    ((V)&NoneObj)
#define True_   ((V)&TrueObj)
#define False_  ((V)&FalseObj)
#define NotImpl ((V)&NotImplObj)
#define BOOL(c) ((c) ? True_ : False_)

/* -- casts and tests -- */
#define AS_STR(v)   ((Str *)(v))
#define AS_LIST(v)  ((List *)(v))
#define AS_TUPLE(v) ((Tuple *)(v))
#define AS_DICT(v)  ((Dict *)(v))
#define AS_FLOAT(x) (((Float *)(x))->v)
#define IS_STR(v)   (TYPE(v) == &StrType)
#define IS_LIST(v)  (TYPE(v) == &ListType)
#define IS_TUPLE(v) (TYPE(v) == &TupleType)
#define IS_DICT(v)  (TYPE(v) == &DictType)
#define IS_FLOAT(v) (TYPE(v) == &FloatType)
#define IS_BIG(v)   (!IS_SMALL(v) && ((Obj *)(v))->type == &IntType)
#define IS_INTLIKE(v) (IS_SMALL(v) || TYPE(v) == &IntType || TYPE(v) == &BoolType)

/* -- object.c: the type machinery -- */
void   type_ready(Type *t);
int    is_subtype(Type *a, Type *b);
int    isinstance_(V v, Type *t);
V      type_lookup(Type *t, V name); /* along the MRO, no binding; NULL if none (no error) */
V      getattr_(V obj, V name);
V      getattr_str(V obj, const char *name);
V      getattr_opt(V obj, V name); /* NULL and no error if it is not there */
int    setattr_(V obj, V name, V value);
int    hasattr_(V obj, V name);
V      generic_getattr(V obj, V name);
int    generic_setattr(V obj, V name, V value);
V      call(V f, int argc, V *argv, V kw);
V      call0(V f);
V      call1(V f, V a);
V      call2(V f, V a, V b);
V      call_method(V obj, const char *name, int argc, V *argv);
V      repr_(V v);
V      str_(V v);
int64_t hash_(V v);
V      richcmp(V a, V b, int op);
int    eq(V a, V b);        /* -1 error */
int    lt(V a, V b);        /* -1 error */
int    truth(V v);          /* -1 error */
V      binop(V a, V b, int op);
V      inplace(V a, V b, int op);
V      unop(V v, int op);
V      iter_(V v);
V      next_(V it);         /* NULL and no exception: no more */
int64_t len_(V v);
V      getitem(V o, V k);
int    setitem(V o, V k, V v);
int    contains(V o, V k);
const char *type_name(V v);
V      new_instance(Type *t);
V      type_new_heap(V name, V bases, V dict);
V      cfunc_new(const char *name, cfunc_t fn, V self, int flags);
void   add_method(Type *t, const char *name, cfunc_t fn, int flags);
void   add_getset(Type *t, const char *name, V (*get)(V), int (*set)(V, V));
void   dict_set_str(V d, const char *k, V v);
V      dict_get_str(V d, const char *k);
V      method_new(V func, V self);
V      unwrap_value(V self, Type *t); /* a subclass instance's built-in value, or self */
int    check_args(const char *fname, int argc, int min, int max);
V      kwarg(V kw, const char *name);

/* -- errors (exc.c) -- */
V    py_raise(Type *t, const char *fmt, ...);
V    py_raise_v(V exc);
V    py_raise_obj(Type *t, V arg);
int  err_occurred(Type *t); /* the current exception is a t */
void err_clear(void);
V    err_fetch(void);
V    exc_new(Type *t, V args);
V    exc_str(V e);
void exc_add_tb(V e, Code *c, int line);
void print_exception(V e);
V    err_nomem(void);
V    type_error_operands(const char *op, V a, V b);
void exc_init(void);

/* -- ints and floats (num.c) -- */
V       int_from_i64(int64_t i);
V       int_from_u64(uint64_t u);
V       int_from_double(double d); /* NULL + OverflowError for inf, ValueError for nan */
int     int_to_i64(V v, int64_t *out); /* 0 if it does not fit (no error set) */
int64_t int_as_i64(V v);               /* sets OverflowError; check err with ts.exc */
double  int_to_double(V v);            /* OverflowError: check ts.exc */
V       int_parse(const char *s, int64_t n, int base); /* NULL + ValueError */
V       int_to_str(V v, int base);
int     int_sign(V v);
V       int_neg(V v);
int     int_cmp(V a, V b);
V       int_binop(V a, V b, int op);
V       float_new(double d);
V       float_binop(V a, V b, int op);
V       float_repr(V v);
int64_t hash_double(double d);
int     num_to_double(V v, double *out); /* 0 if not a number (no error) */
V       index_(V v); /* an int from __index__, or TypeError */
int     index_i64(V v, int64_t *out); /* -1 error */
V       int_pow_mod(V b, V e, V m);
V       int_bit_length(V v);
V       int_from_bytes_(const uint8_t *b, int64_t n, int little, int sign);
void    num_init(void);

/* -- strings (str.c) -- */
V    str_new(const char *s, int64_t n);
V    str_cstr(const char *s);
V    str_intern(const char *s);
V    str_intern_v(V s);
V    str_fmt(const char *fmt, ...);
V    str_concat(V a, V b);
int  str_eq(V a, V b);
int  str_eq_c(V s, const char *c);
uint64_t str_hash(V s);
V    str_from_cp(uint32_t cp);
V    str_repr(V s);
V    ascii_of(V v); /* ascii() */
V    str_format_spec(V v, V spec); /* format(v, spec) for the built-in kinds */
V    format_(V v, V spec);          /* __format__ */
V    str_mod(V fmt, V args);
V    str_join(V sep, V items);
V    bytes_new(const uint8_t *s, int64_t n);
int  utf8_decode(const char *s, int64_t n, int64_t *i, uint32_t *cp);
int  utf8_encode(uint32_t cp, char *out);
int64_t str_cp_offset(Str *s, int64_t i); /* byte offset of code point i */
const char *cstr(V s);
void str_init(void);

/* A growing buffer of bytes (sb.c in str.c). */
typedef struct {
    char   *p;
    int64_t n, cap;
} SB;
void sb_init(SB *b);
void sb_add(SB *b, const char *s, int64_t n);
void sb_addc(SB *b, char c);
void sb_adds(SB *b, const char *s);
void sb_addv(SB *b, V s); /* a str */
void sb_fmt(SB *b, const char *fmt, ...);
V    sb_str(SB *b);       /* the buffer as a str, freed */
void sb_free(SB *b);

/* -- lists, tuples, ranges, slices (list.c) -- */
V    list_new(int64_t n);
int  list_append(V l, V v);
V    list_from_iter(V it);
int  list_extend(V l, V it);
V    list_sort_(V l, V key, int reverse);
V    tuple_new(int64_t n);
V    tuple_pack(int n, ...);
V    tuple_from_list(V l);
V    seq_to_tuple(V v);
V    range_new(int64_t start, int64_t stop, int64_t step);
V    slice_new(V a, V b, V c);
int  slice_indices(V s, int64_t len, int64_t *start, int64_t *stop, int64_t *step, int64_t *slen);
V    seqiter_new(Type *t, V seq);
int  seq_index(V idx, int64_t len, int64_t *out, const char *what);
void list_init(void);

/* -- dicts and sets (dict.c) -- */
V    dict_new(void);
V    dict_get(V d, V k);        /* NULL: not there (error if ts.exc) */
int  dict_set(V d, V k, V v);
int  dict_del(V d, V k);        /* 0 done, 1 not there, -1 error */
int  dict_next(V d, int64_t *pos, V *k, V *v);
V    dict_copy(V d);
int  dict_update(V d, V other);
V    dict_get_hashed(V d, V k, uint64_t h);
V    dict_missing(V self, V d, V k); /* d[k] for self, a subclass of dict, with its __missing__ */
V    set_new(Type *t);
int  set_add(V s, V k);
int  set_contains(V s, V k);
int  set_discard(V s, V k);
int  set_next(V s, int64_t *pos, V *k);
int  set_update(V s, V it);
void dict_init(void);

/* -- the compiler and the virtual machine -- */
V    compile_source(const char *src, int64_t n, V filename, int mode, V source_obj); /* a Code, or NULL */
#define MODE_EXEC   0
#define MODE_EVAL   1
#define MODE_SINGLE 2
V    vm_run(Frame *f);
V    vm_call_func(Func *fn, int argc, V *argv, V kw);
Frame *frame_new(Code *c, V globals, V locals, Func *fn);
V    func_new(Code *c, V globals);
V    eval_code(Code *c, V globals, V locals);
V    gen_send(V gen, V value, int *yielded);
int  stack_ok(void); /* RecursionError if the C stack is nearly full */
void vm_init(void);

/* -- modules (builtins.c, modules.c, import.c) -- */
extern V builtins_dict, sys_modules, sys_dict;
V    module_new(V name);
V    import_module(V name, V globals, V fromlist, int level);
V    builtin_print(int argc, V *argv, V kw);
void builtins_init(void);
void modules_init(void);
void import_init(V argv0dir);
V    stdout_write(const char *s, int64_t n);
void stdout_flush(void);
V    file_open(V path, const char *mode);
V    pyjson_init(void);
V    py_collections_init(void);
V    py_itertools_init(void);
V    py_functools_init(void);
V    frozen_module(const char *name); /* a module written in Python, kept in the binary */

/* The interned names the interpreter looks up often. */
extern V s___init__, s___new__, s___repr__, s___str__, s___call__, s___len__, s___getitem__, s___setitem__,
    s___delitem__, s___iter__, s___next__, s___contains__, s___eq__, s___ne__, s___lt__, s___le__, s___gt__,
    s___ge__, s___hash__, s___bool__, s___name__, s___class__, s___dict__, s___enter__, s___exit__,
    s___getattr__, s___getattribute__, s___setattr__, s___delattr__, s___get__, s___set__, s___delete__,
    s___doc__, s___module__, s___qualname__, s___main__, s___builtins__, s___index__, s___format__,
    s___missing__, s___neg__, s___pos__, s___invert__, s___abs__, s___int__, s___float__, s___round__,
    s___reversed__, s___set_name__, s___init_subclass__, s___class_getitem__, s___file__, s___import__,
    s___all__, s___path__, s___package__, s___spec__, s___loader__, s___annotations__, s___slots__,
    s___mro_entries__, s___prepare__, s___trunc__, s___floor__, s___ceil__, s___length_hint__,
    s_write, s_flush, s_read, s_readline, s_keys, s_items, s_values, s_send, s_throw, s_close,
    s___orig_bases__, s___qualname, s_empty, s___await__, s___aiter__, s___bytes__, s___sizeof__,
    s___dir__, s___del__, s___copy__, s___deepcopy__, s___reduce__, s___fspath__, s___matmul__;
extern const char *binop_dunder[NBINOPS], *binop_rdunder[NBINOPS], *binop_idunder[NBINOPS], *binop_symbol[NBINOPS];
extern V binop_names[NBINOPS], binop_rnames[NBINOPS], binop_inames[NBINOPS];

/* Program-wide settings. */
extern V   main_dir;   /* the script's directory */
extern int interactive;

#endif /* PY_H */
