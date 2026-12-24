/* nyrf's Lua: a Lua 5.4 of our own, written over userland/lang/.
 *
 * Source text goes through three stages. lex.c cuts it into tokens;
 * parse.c builds a tree of the whole chunk, resolving every name as it
 * goes (a local's slot, an upvalue's index, or a field of _ENV); code.c
 * turns the tree into bytecode for a stack machine. vm.c runs that
 * bytecode: each function's frame has its locals in fixed slots and an
 * operand stack above them, and a call from Lua to Lua is a new frame in
 * the same loop, so recursion in Lua never grows the C stack.
 *
 * Values are 16 bytes: a type and a union. Strings, tables, closures,
 * upvalues, prototypes, coroutines and userdata live on the collected
 * heap of userland/lang/gc.h; the trace hook in object.c marks what each
 * refers to. Strings of up to 40 bytes are interned, so comparing them is
 * comparing pointers; the intern table is weak, pruned before each sweep.
 *
 * Errors jump (plat_longjmp) to the innermost pcall, or to the top of the
 * coroutine they happen in. Each coroutine runs on a C stack of its own
 * (plat_ctx_switch), so yield works from anywhere: inside pcall, a
 * metamethod or a sort comparison. */
#ifndef NYLUA_H
#define NYLUA_H

#include "../lang/dtoa.h"
#include "../lang/gc.h"
#include "../lang/plat.h"

/* The functions of doubles: on nyrf the double-double ones of
 * userland/lang/dmath.h, correctly rounded where nyrf's libm is a few
 * units off; elsewhere the C library's, which already are. */
#ifdef PLAT_NYRF
#include "../lang/dmath.h"
#define l_pow(x, y) dm_pow((x), (y))
#define l_exp(x)    ((x) == (x) && !isinf(x) ? dm_exp(x) : exp(x))
#define l_log(x)    ((x) > 0 && !isinf(x) ? dm_log(x) : log(x))
#define l_log2(x)   ((x) > 0 && !isinf(x) ? dm_log2(x) : log2(x))
#define l_log10(x)  ((x) > 0 && !isinf(x) ? dm_log10(x) : log10(x))
#define l_sin(x)    ((x) == (x) && !isinf(x) ? dm_sin(x) : sin(x))
#define l_cos(x)    ((x) == (x) && !isinf(x) ? dm_cos(x) : cos(x))
#define l_tan(x)    ((x) == (x) && !isinf(x) ? dm_tan(x) : tan(x))
#else
#define l_pow   pow
#define l_exp   exp
#define l_log   log
#define l_log2  log2
#define l_log10 log10
#define l_sin   sin
#define l_cos   cos
#define l_tan   tan
#endif

typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State *L);

/* -- values -- */

enum {
    T_NIL,
    T_BOOL,
    T_INT,
    T_FLT,
    T_STR,
    T_TABLE,
    T_LCL,    /* a Lua function */
    T_CFN,    /* a C function, without upvalues (not an object) */
    T_CCL,    /* a C function with upvalues */
    T_THREAD, /* a coroutine */
    T_UDATA,
    T_PROTO, /* objects only, never values */
    T_UPVAL
};

typedef struct Value {
    union {
        int64_t       i;
        double        n;
        void         *p;
        lua_CFunction f;
        int           b;
    } u;
    int tt;
} Value;

#define isnil(v)   ((v)->tt == T_NIL)
#define isfalsy(v) ((v)->tt == T_NIL || ((v)->tt == T_BOOL && (v)->u.b == 0))
#define isnum(v)   ((v)->tt == T_INT || (v)->tt == T_FLT)
#define isobj(v)   ((v)->tt >= T_STR && (v)->tt != T_CFN)
#define isfunc(v)  ((v)->tt == T_LCL || (v)->tt == T_CFN || (v)->tt == T_CCL)
#define strv(v)    ((String *)(v)->u.p)
#define tabv(v)    ((Table *)(v)->u.p)
#define lclv(v)    ((LClosure *)(v)->u.p)
#define cclv(v)    ((CClosure *)(v)->u.p)
#define thv(v)     ((lua_State *)(v)->u.p)
#define udv(v)     ((Udata *)(v)->u.p)
#define fltof(v)   ((v)->tt == T_INT ? (double)(v)->u.i : (v)->u.n)

static inline void setnil(Value *v) { v->u.i = 0, v->tt = T_NIL; }
static inline void setbool(Value *v, int b) { v->u.i = b != 0, v->tt = T_BOOL; }
static inline void setint(Value *v, int64_t i) { v->u.i = i, v->tt = T_INT; }
static inline void setflt(Value *v, double n) { v->u.n = n, v->tt = T_FLT; }
static inline void setobj(Value *v, int tt, void *p) { v->u.p = p, v->tt = tt; }
static inline Value vnil(void) { Value v; setnil(&v); return v; }
static inline Value vint(int64_t i) { Value v; setint(&v, i); return v; }
static inline Value vflt(double n) { Value v; setflt(&v, n); return v; }
static inline Value vbool(int b) { Value v; setbool(&v, b); return v; }
static inline Value vobj(int tt, void *p) { Value v; setobj(&v, tt, p); return v; }

/* -- objects -- */

#define STR_SHORT   1 /* interned */
#define STR_HASHED  2 /* extra holds the hash */
#define SHORT_MAX   40

typedef struct String {
    gc_hdr_t       h;     /* tag T_STR; flags STR_*; extra the hash */
    struct String *hnext; /* the next in its intern bucket */
    size_t         len;
    char           s[];   /* len bytes and a '\0' */
} String;

typedef struct Node {
    Value key, val;
} Node;

typedef struct Table {
    gc_hdr_t      h; /* flags: the metamethods known to be absent, when this is a metatable */
    struct Table *meta;
    Value        *arr;   /* t[1] .. t[asize] */
    Node         *node;  /* open addressing, linear probing; hsize a power of two or 0 */
    uint32_t      asize, hsize, hused;
} Table;

typedef struct UpVal {
    gc_hdr_t      h;
    Value        *v;      /* into its thread's stack while open, else &closed */
    Value         closed;
    struct UpVal *next;   /* the thread's open upvalues, highest slot first */
    lua_State    *thread; /* while open */
} UpVal;

typedef struct {
    uint8_t  instack; /* the enclosing function's local, or its upvalue */
    uint16_t idx;
    struct String *name;
} UpvalDesc;

/* What an instruction's operand was, for error messages: "(global 'x')". */
enum { HINT_GLOBAL = 1, HINT_LOCAL, HINT_UPVAL, HINT_FIELD, HINT_METHOD, HINT_CONST };
typedef struct {
    int            pc;
    uint8_t        which; /* 0 the called or indexed thing, 1.. the operands */
    uint8_t        kind;
    struct String *name;
} Hint;

typedef struct Proto {
    gc_hdr_t       h;
    uint32_t      *code;
    int           *lines;
    Value         *k;
    struct Proto **p;
    UpvalDesc     *uv;
    Hint          *hints;
    int            ncode, nk, np, nuv, nhints;
    int            numparams, is_vararg, maxlocals, framesize;
    int            linedefined, lastline;
    String        *source;
    String        *name; /* as declared, for tracebacks: may be NULL */
} Proto;

typedef struct LClosure {
    gc_hdr_t h;
    Proto   *p;
    int      nup;
    UpVal   *up[];
} LClosure;

typedef struct CClosure {
    gc_hdr_t      h;
    lua_CFunction f;
    int           nup;
    int           pad;
    Value         up[];
} CClosure;

enum { UD_PLAIN, UD_FILE };

typedef struct Udata {
    gc_hdr_t h;
    Table   *meta;
    int      kind;
    int      pad;
    size_t   size;
    char     data[];
} Udata;

/* -- calls and coroutines -- */

typedef struct CallInfo {
    struct CallInfo *prev, *next;
    const uint32_t  *pc;     /* a Lua frame's next instruction, while it calls */
    int              func;   /* the stack index of the function; results go here */
    int              base;   /* its first local */
    int              top;    /* the end of its frame */
    int              nresults; /* wanted, or -1 for all */
    int              nvarargs;
    uint8_t          lua;
    uint8_t          fresh;  /* luaV_execute returns when this frame does */
    uint8_t          tail;   /* entered by a tail call */
} CallInfo;

typedef struct ErrJmp {
    struct ErrJmp *prev;
    plat_jmp_t     b;
} ErrJmp;

enum { CO_RUNNING, CO_SUSPENDED, CO_NORMAL, CO_DEAD };

struct lua_State {
    gc_hdr_t   h;
    Value     *stack;
    int        stacksize, top;
    CallInfo   base_ci;
    CallInfo  *ci;
    int        nci;
    int        nccalls;   /* C levels: nested executes, calls from C */
    UpVal     *openupval;
    ErrJmp    *errjmp;
    Value      errval;
    Value      errfunc;   /* the innermost xpcall's message handler, or nil */
    int        nmulti;    /* how many values the last open-ended call or ... left */
    int        status;
    int        errored;
    int        nxfer;     /* values passed by resume or yield */
    int        started;
    plat_ctx_t ctx;       /* where its C stack stopped, while it does not run */
    char      *cstack;    /* its own C stack (NULL for the main one) */
    char      *cstack_top;
    char      *cstack_limit; /* below this the C stack has overflowed */
    lua_State *resumer;
};

#define LUA_MULTRET  (-1)
#define MAXSTACK     1000000
#define MAXCCALLS    200
#define MINSTACK     24
#define CO_CSTACK    (64 * 1024)

/* -- metamethods -- */

enum {
    TM_INDEX,
    TM_NEWINDEX,
    TM_GC,
    TM_MODE,
    TM_LEN,
    TM_EQ,
    TM_ADD,
    TM_SUB,
    TM_MUL,
    TM_MOD,
    TM_POW,
    TM_DIV,
    TM_IDIV,
    TM_BAND,
    TM_BOR,
    TM_BXOR,
    TM_SHL,
    TM_SHR,
    TM_UNM,
    TM_BNOT,
    TM_LT,
    TM_LE,
    TM_CONCAT,
    TM_CALL,
    TM_CLOSE,
    TM_TOSTRING,
    TM_NAME,
    TM_PAIRS,
    TM_METATABLE,
    TM_N
};

/* -- the one interpreter's global state -- */

typedef struct {
    Table     *globals;  /* _G */
    Table     *loaded;   /* package.loaded */
    Table     *registry; /* things C keeps: the file metatable */
    Table     *strmeta;  /* every string's metatable */
    lua_State *mainthread, *current;
    String    *tmname[TM_N];
    String   **strt;
    uint32_t   strt_size, strt_n;
    String    *memerr;
    int        pause;    /* gc_pause depth taken by the compiler */
    uint64_t   rng[4];
    uint64_t   clock0;
    char      *script_dir;
} Global;

extern Global G;

/* -- bytecode: 32-bit words, the opcode in the low byte, A in the other 24
 *    (B the next 12 bits, C the top 12, when there are two). The
 *    instructions marked "+w" take the next word too, a jump offset. -- */

enum {
    OP_NOP,
    OP_POP,       /* A: pop A values */
    OP_LOADNIL,   /* A: push A nils */
    OP_LOADTRUE,
    OP_LOADFALSE,
    OP_LOADK,     /* push k[A] */
    OP_LOADI,     /* push the integer sA */
    OP_GETL,      /* push local A */
    OP_SETL,      /* pop into local A */
    OP_GETU,      /* push upvalue A */
    OP_SETU,
    OP_GETUF,     /* push up[B][k[C]] - a global */
    OP_SETUF,     /* up[B][k[C]] = pop */
    OP_GETT,      /* t k -> t[k] */
    OP_SETT,      /* t k v -> (t[k] = v) */
    OP_GETF,      /* t -> t[k[A]] */
    OP_SETF,      /* t v -> (t[k[A]] = v) */
    OP_SETTD,     /* v on top, t and k A below it: t[k] = v; pop v */
    OP_SELF,      /* o -> o[k[A]] o */
    OP_NEWTABLE,  /* B array size, C hash size */
    OP_TSET,      /* t, A pending items, k, v -> t[k] = v (t stays) */
    OP_TSETF,     /* t, B pending items, v -> t[k[C]] = v */
    OP_SETLIST,   /* +w start: t v1..vA -> t[start..] = v (t stays) */
    OP_SETLISTV,  /* +w start: the same with A + nmulti values */
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW, OP_IDIV,
    OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR,
    OP_ADDI,      /* x + sA */
    OP_SUBI,      /* x - sA */
    OP_UNM, OP_BNOT, OP_NOT, OP_LEN,
    OP_CONCAT,    /* A values joined */
    OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE,
    OP_JMP,       /* sA */
    OP_JMPF,      /* pop; jump sA if it was false or nil */
    OP_JMPT,
    OP_JMPFK,     /* jump sA keeping the value if it is false or nil, else pop it */
    OP_JMPTK,
    OP_JEQF, OP_JNEF, OP_JLTF, OP_JLEF, OP_JGTF, OP_JGEF, /* pop two; jump sA unless the comparison holds */
    OP_CALL,      /* B arguments, C - 1 results (C 0: all) */
    OP_CALLV,     /* B + nmulti arguments */
    OP_TAILCALL,  /* B arguments */
    OP_TAILCALLV,
    OP_RETURN,    /* A values */
    OP_RETURNV,   /* A + nmulti values */
    OP_VARARG,    /* A - 1 values (A 0: all) */
    OP_CLOSURE,   /* push a closure of p[A] */
    OP_CLOSE,     /* close the upvalues from local A up */
    OP_GOTO,      /* +w: close from local A up (0xFFFFFF: none), then jump */
    OP_FORPREP,   /* +w: locals A.. are the loop's: init limit step var */
    OP_FORLOOP,   /* +w */
    OP_TFORPREP,  /* pop 3 into locals A, A+1, A+2 */
    OP_TFORCALL,  /* B: locals A+3.. = A(A+1, A+2), B of them */
    OP_TFORLOOP,  /* +w: if local A+3 is not nil, A+2 = it, jump */
    OP_COUNT
};

#define GET_OP(i) ((int)((i) & 0xFF))
#define GET_A(i)  ((int)((i) >> 8))
#define GET_SA(i) ((int)((int32_t)(i) >> 8))
#define GET_B(i)  ((int)(((i) >> 8) & 0xFFF))
#define GET_C(i)  ((int)((i) >> 20))
#define MK_A(o, a)    ((uint32_t)(o) | ((uint32_t)(a) << 8))
#define MK_BC(o, b, c) ((uint32_t)(o) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 20))
#define NO_CLOSE 0xFFFFFF

/* -- object.c: strings, tables, functions, the collector's hooks -- */
String   *luaS_newlstr(const char *s, size_t len);
String   *luaS_new(const char *s);
String   *luaS_newlong(size_t len); /* len > SHORT_MAX, contents to be filled */
uint32_t  luaS_hash(String *s);
int       luaS_eq(const String *a, const String *b);
Table    *luaH_new(int narr, int nhash);
Value     luaH_get(Table *t, const Value *key);
Value     luaH_getint(Table *t, int64_t k);
Value     luaH_getstr(Table *t, String *s);
void      luaH_set(lua_State *L, Table *t, const Value *key, const Value *val);
void      luaH_setint(lua_State *L, Table *t, int64_t k, const Value *val);
void      luaH_setstr(lua_State *L, Table *t, String *k, const Value *val);
int64_t   luaH_getn(Table *t);
int       luaH_next(lua_State *L, Table *t, Value *key, Value *val);
void      luaH_resize(lua_State *L, Table *t, uint32_t narr, uint32_t nhash);
LClosure *luaF_newlclosure(Proto *p);
CClosure *luaF_newcclosure(lua_CFunction f, int nup);
Proto    *luaF_newproto(void);
UpVal    *luaF_findupval(lua_State *L, Value *slot);
void      luaF_close(lua_State *L, Value *level);
Udata    *luaU_new(size_t size, int kind);
lua_State *luaE_newthread(void);
void      luaE_init(void *stack_base);
int       luaO_rawequal(const Value *a, const Value *b);
int       luaO_str2num(const char *s, size_t len, Value *out); /* 1 if s is all a number */
int       luaO_fmtnum(char *buf, const Value *v);              /* integers and floats as tostring does */
int       luaO_flt2int(double d, int64_t *out, int mode);      /* mode 0 exact, 1 floor, 2 ceil */
Table    *luaO_meta(const Value *v);
Value     luaT_gettm(const Value *v, int tm); /* the metamethod, or nil */
Value     luaT_fasttm(Table *mt, int tm);
const char *luaO_typename(int tt);
const char *luaO_objtypename(const Value *v); /* with __name */
void      luaO_chunkid(char *out, size_t cap, const char *source);

/* -- vm.c: running, calling, errors -- */
void      luaV_execute(lua_State *L, CallInfo *ci);
CallInfo *luaD_precall(lua_State *L, int func, int nresults);
void      luaD_call(lua_State *L, int func, int nresults);
int       luaD_pcall(lua_State *L, int func, int nresults, Value errfunc);
void      luaD_checkstack(lua_State *L, int n);
void      luaD_throw(lua_State *L) __attribute__((noreturn));
void      luaG_runerror(lua_State *L, const char *fmt, ...) __attribute__((noreturn));
void      luaG_errorvalue(lua_State *L, Value v) __attribute__((noreturn));
void      luaG_typeerror(lua_State *L, const Value *v, const char *op, int which) __attribute__((noreturn));
void      luaG_where(lua_State *L, int level, char *out, size_t cap);
int       luaG_currentline(lua_State *L, CallInfo *ci);
void      luaG_traceback(lua_State *L, lua_State *L1, const char *msg, int level, char **out, size_t *outlen);
Value     luaV_get(lua_State *L, Value t, Value k);
void      luaV_set(lua_State *L, Value t, Value k, Value v);
Value     luaV_arith(lua_State *L, Value a, Value b, int tm);
int       luaV_equal(lua_State *L, Value a, Value b);
int       luaV_lessthan(lua_State *L, Value a, Value b);
int       luaV_lessequal(lua_State *L, Value a, Value b);
Value     luaV_len(lua_State *L, Value v);
void      luaV_concat(lua_State *L, int n); /* the top n values, into one */
String   *luaV_tostring(lua_State *L, Value v); /* with __tostring and __name */
int       luaV_tonumber(const Value *v, Value *out);
int       luaV_tointeger(const Value *v, int64_t *out); /* exact */
const char *luaD_cfuncname(lua_CFunction f);
void      luaD_regname(lua_CFunction f, const char *name);
int       luaB_resume(lua_State *L, lua_State *co, int nargs);

/* -- parse.c and code.c -- */
/* The chunk's main function, or an error (the message in L->errval) thrown. */
LClosure *luaY_load(lua_State *L, const char *src, size_t len, const char *chunkname);

typedef struct luaL_Reg {
    const char   *name;
    lua_CFunction func;
} luaL_Reg;

/* -- the C functions' view of the stack: arguments 1..n, results pushed -- */
#define nargs(L)    ((L)->top - (L)->ci->base)
#define ARG(L, i)   (&(L)->stack[(L)->ci->base + (i) - 1])
Value  *luaL_arg(lua_State *L, int i);       /* the i-th argument, or a nil */
void    lua_push(lua_State *L, Value v);
void    lua_pushstr(lua_State *L, const char *s);
void    lua_pushlstr(lua_State *L, const char *s, size_t n);
void    lua_pushfstr(lua_State *L, const char *fmt, ...);
int64_t luaL_checkint(lua_State *L, int i);
int64_t luaL_optint(lua_State *L, int i, int64_t def);
double  luaL_checknum(lua_State *L, int i);
double  luaL_optnum(lua_State *L, int i, double def);
String *luaL_checkstr(lua_State *L, int i);  /* numbers become strings */
const char *luaL_optstr(lua_State *L, int i, const char *def);
Table  *luaL_checktable(lua_State *L, int i);
void    luaL_checkany(lua_State *L, int i);
void    luaL_argerror(lua_State *L, int i, const char *msg) __attribute__((noreturn));
void    luaL_typeerror(lua_State *L, int i, const char *expected) __attribute__((noreturn));
void    luaL_error(lua_State *L, const char *fmt, ...) __attribute__((noreturn));
void    luaL_setfuncs(lua_State *L, Table *t, const char *prefix, const struct luaL_Reg *l);
Table  *luaL_newlib(lua_State *L, const char *name, const struct luaL_Reg *l);
void    lua_call(lua_State *L, int nargs, int nresults); /* function and args on top */
Value   lua_call1(lua_State *L, Value f, int n, const Value *args); /* one result */
String *lua_tolstr(lua_State *L, int i); /* luaV_tostring of argument i */

/* -- the libraries -- */
void luaopen_base(lua_State *L);
void luaopen_string(lua_State *L);
void luaopen_table(lua_State *L);
void luaopen_math(lua_State *L);
void luaopen_io(lua_State *L);
void luaopen_os(lua_State *L);
void luaopen_nyrf(lua_State *L);
void luaopen_utf8(lua_State *L);

/* -- output: stdout buffered, flushed at newlines on the terminal -- */
void out_write(int fd, const char *s, size_t n);
void out_flush(void);
extern int out_tty;

/* a buffer that grows, in plain memory */
typedef struct {
    char  *p;
    size_t n, cap;
} Buf;
void buf_add(Buf *b, const char *s, size_t n);
void buf_addc(Buf *b, char c);
void buf_addstr(Buf *b, const char *s);
void buf_free(Buf *b);

#endif /* NYLUA_H */
