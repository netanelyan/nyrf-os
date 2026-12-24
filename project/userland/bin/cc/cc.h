/* cc's shared declarations: the records every pass hands to the next.
 *
 * cc is one translation unit - cc.c includes the parts in this directory
 * in order - so everything here is static, and a part may call anything
 * declared above it or here. The parts:
 *
 *   util.c    memory, buffers, files, and the messages: file:line:col,
 *             the source line with a caret, and recovery after an error
 *   lex.c     text into tokens; numbers worked out exactly, floating ones
 *             to the nearest double or float
 *   pp.c      the preprocessor
 *   type.c    types, and the type of every expression
 *   parse.c   declarations, statements and expressions into a typed tree,
 *             with the warnings that need the tree
 *   init.c    initialisers: braces, designators, strings
 *   gen.c     the tree into x86-64 machine code
 *   link.c    objects (cc -c), the layout, and the ELF file
 *
 * The calling convention is cc's own, the same for every function a
 * program has, since cc compiles all of them: every argument is pushed,
 * right to left, in slots of eight bytes - a struct in as many as it
 * needs - and the caller takes them off again. Integers and pointers come
 * back in rax, float and double in xmm0; a struct comes back through a
 * pointer the caller pushes last, to space of its own, and that pointer is
 * in rax after. A va_list is then just a pointer walking the slots. */

typedef struct File        File;
typedef struct Token       Token;
typedef struct Hide        Hide;
typedef struct Type        Type;
typedef struct Member      Member;
typedef struct Obj         Obj;
typedef struct Node        Node;
typedef struct Initializer Initializer;
typedef struct Reloc       Reloc;

/* -- util.c -- */

typedef struct {
    char *p;
    int   n, cap;
} Buf;

static void       *xalloc(size_t n);
static char       *xstrdup(const char *s);
static char       *xstrndup(const char *s, int n);
static char       *format(const char *fmt, ...);
static void        buf_add(Buf *b, const void *p, int n);
static void        buf_str(Buf *b, const char *s);
static void        buf_printf(Buf *b, const char *fmt, ...);
static char       *read_file(const char *path, long *len);
static int         file_exists(const char *path);
static void        error_tok(Token *t, const char *fmt, ...);
static void        warn_tok(Token *t, const char *fmt, ...);
static void        note_tok(Token *t, const char *fmt, ...);
static void        fatal(const char *fmt, ...);

/* What -W and -w asked for. */
enum {
    W_IMPLICIT     = 1 << 0,  /* a call to a function never declared */
    W_RETURN       = 1 << 1,  /* the end of a function that should return a value */
    W_CONVERSION   = 1 << 2,  /* a pointer from an integer, or the other way */
    W_POINTER      = 1 << 3,  /* pointers to different things mixed */
    W_FORMAT       = 1 << 4,  /* printf's and scanf's conversions against their arguments */
    W_UNUSED       = 1 << 5,  /* a variable never used */
    W_PARENTHESES  = 1 << 6,  /* an assignment as a condition */
    W_UNUSED_VALUE = 1 << 7,  /* a value worked out and thrown away */
    W_SHIFT        = 1 << 8,  /* a shift by more than the width */
    W_DIV_ZERO     = 1 << 9,
    W_UNUSED_FUNC  = 1 << 10, /* a static function never used */
    W_MISC         = 1 << 11,
};
#define W_DEFAULT (W_IMPLICIT | W_RETURN | W_CONVERSION | W_POINTER | W_FORMAT | W_SHIFT | W_DIV_ZERO | W_MISC)
#define W_ALL     (W_DEFAULT | W_UNUSED | W_PARENTHESES | W_UNUSED_VALUE | W_UNUSED_FUNC)

static int warnings = W_DEFAULT;
static int werror;
static int nerrors, nwarnings;
static int colour; /* the messages in colour: their stream is a terminal */

/* -- lex.c -- */

struct File {
    char *name;     /* as the messages give it */
    char *contents;
    int   index;
    int   once;     /* #pragma once was in it */
};

enum { TK_IDENT, TK_PUNCT, TK_NUM, TK_STR, TK_EOF };

struct Hide {
    char *name;
    Hide *next;
};

struct Token {
    int     kind;
    Token  *next;
    long    val;     /* an integer constant's value */
    double  fval;    /* a floating constant's */
    Type   *ty;      /* a constant's type, or a string's */
    char   *loc;     /* the spelling, in its file */
    int     len;
    char   *str;     /* a string's bytes, escapes undone: for a wide one, 4 to an element */
    int     str_len; /* in bytes, the terminator not counted */
    File   *file;
    char   *fname;   /* the name messages give: #line may change it */
    int     line, col;
    int     bol, space; /* first on its line; a space before it */
    Hide   *hide;
    Token  *origin;  /* for a token out of a macro: the name that was expanded */
    int     from_arg; /* it came out of a macro's argument, from where the program wrote it */
};

static Token *tokenize(File *f);
static Token *tokenize_file(const char *path);
static File  *new_file(const char *name, char *contents);
static int    equal(const Token *t, const char *s);
static Token *skip(Token *t, const char *s);
static int    consume(Token **rest, Token *t, const char *s);
static Token *new_token(int kind, char *start, int len, Token *like);
static Token *copy_token(const Token *t);
static int    is_keyword(const Token *t);

static File **files;
static int    nfiles_in, cap_files_in;

/* -- pp.c -- */

static Token *preprocess(Token *t);
static void   define_macro(const char *name, const char *body);
static void   undef_macro(const char *name);
static void   pp_init(void);
static char **include_dirs;
static int    ninclude_dirs;

/* -- type.c -- */

enum {
    TY_VOID, TY_BOOL, TY_CHAR, TY_SHORT, TY_INT, TY_LONG, TY_FLOAT, TY_DOUBLE,
    TY_PTR, TY_ARRAY, TY_STRUCT, TY_FUNC,
};

struct Type {
    int     kind;
    int     size, align;
    int     unsig;
    int     is_const, is_volatile;
    int     is_ll;     /* long long: the same as long, but printf's checks tell them apart */
    int     is_enum;
    Type   *origin;    /* what a qualified copy was copied from */
    Type   *base;      /* a pointer's or an array's element */
    int     len;       /* an array's, -1 if not given */
    Member *members;   /* a struct's or a union's */
    int     is_union, complete, is_flexible, is_packed;
    char   *tag;
    Type   *ret;       /* a function's */
    Type  **params;
    Token **pnames;
    int     nparams, variadic, unprototyped;
    Token  *name;      /* a declarator's name */
    Token  *name_pos;
    char   *typedef_name;
};

struct Member {
    Member *next;
    Type   *ty;
    Token  *name;      /* NULL for an anonymous struct or union in a struct */
    Token  *tok;
    int     idx;
    int     offset;
    int     is_bitfield, bit_offset, bit_width;
};

static Type *ty_void, *ty_bool, *ty_char, *ty_schar, *ty_uchar, *ty_short, *ty_ushort, *ty_int, *ty_uint, *ty_long,
    *ty_ulong, *ty_llong, *ty_ullong, *ty_float, *ty_double, *ty_ldouble;

static void  types_init(void);
static int   is_integer(const Type *t);
static int   is_flonum(const Type *t);
static int   is_numeric(const Type *t);
static int   is_scalar(const Type *t);
static int   is_pointerish(const Type *t);
static Type *copy_type(const Type *t);
static Type *unqual(Type *t);
static Type *pointer_to(Type *base);
static Type *array_of(Type *base, int len);
static Type *func_type(Type *ret);
static Type *struct_type(void);
static int   align_to(int n, int a);
static int   is_compatible(Type *a, Type *b);
static void  add_type(Node *n);
static char *type_str(Type *t);
static char *type_decl(Type *t, const char *name);

/* -- parse.c -- */

struct Obj {
    Obj   *next;
    char  *name;      /* as the linker knows it: a static's carries its file */
    char  *src_name;  /* as the program wrote it */
    Type  *ty;
    Token *tok;
    int    is_local, is_param, is_func, is_static, is_extern, is_inline, is_tentative;
    int    is_definition;
    int    used, set;  /* named in an expression; written to */
    int    offset;     /* a local's from rbp */
    int    align;
    int    tu;         /* which file it is in */
    int    repl_hoisted;
    /* A global variable's: */
    char  *init_data;
    Reloc *rel;
    int    has_init;
    int    is_string;  /* a string literal, in the read-only data */
    /* A function's: */
    Node  *body;
    Obj   *locals;
    Obj   *params;
    int    stack_size;
    int    params_size; /* the bytes its arguments take on the stack */
    int    ret_ptr;     /* it returns a struct: through a pointer at rbp + 16 */
    int    noreturn;
    Obj  **refs;        /* the globals it names, for what is linked */
    int    nrefs, cap_refs;
    int    live;
    int    nstatics;    /* its static locals, for their names */
};

struct Reloc {
    Reloc *next;
    int    offset;
    char  *label;
    long   addend;
};

enum {
    ND_NULL_EXPR, ND_NUM, ND_VAR, ND_ADD, ND_SUB, ND_MUL, ND_DIV, ND_MOD, ND_BITAND, ND_BITOR, ND_BITXOR, ND_SHL,
    ND_SHR, ND_EQ, ND_NE, ND_LT, ND_LE, ND_ASSIGN, ND_COND, ND_COMMA, ND_MEMBER, ND_ADDR, ND_DEREF, ND_NOT,
    ND_BITNOT, ND_NEG, ND_LOGAND, ND_LOGOR, ND_CAST, ND_CALL, ND_SYSCALL, ND_PREINC, ND_POSTINC, ND_MEMZERO,
    ND_STMT_EXPR, ND_SETJMP, ND_LONGJMP, ND_VA_START, ND_SQRT, ND_TRAP, ND_MEMCPY, ND_MEMSET,
    ND_RETURN, ND_IF, ND_FOR, ND_DO, ND_SWITCH, ND_CASE, ND_BLOCK, ND_BREAK, ND_CONTINUE, ND_GOTO, ND_LABEL,
    ND_EXPR_STMT, ND_ASM,
};

struct Node {
    int     kind;
    Node   *next;
    Type   *ty;
    Token  *tok;
    Node   *lhs, *rhs, *cond, *then, *els, *init, *inc, *body, *args;
    long    val;        /* an integer constant; ++'s step */
    double  fval;       /* a floating constant */
    Obj    *var;
    Member *member;
    Obj    *ret_buf;    /* a call's: where a struct it returns goes */
    Type   *func_ty;    /* a call's: the type of what is called */
    int     brk, cont;  /* labels */
    Node   *cases, *case_next, *dflt;
    long    case_end;   /* case a ... b */
    int     label;
    char   *label_name;
    int     parens;     /* it was written in ( ) */
    int     nargs;
};

static Obj  *globals;
static Obj **func_order; /* functions in the order they are defined, for the layout */
static int   nfuncs, cap_funcs;
static int   tu;         /* the file being parsed: its statics' names carry it */
static void  parse(Token *t);
static long  const_expr(Token **rest, Token *t);
static long  eval(Node *n);
static long  eval2(Node *n, char ***label);
static double eval_double(Node *n);
static int   is_const_expr(Node *n);
static Node *new_cast(Node *e, Type *ty);
static Obj  *find_global(const char *name);
static Node *assign(Token **rest, Token *t);
static Type *declarator(Token **rest, Token *t, Type *ty);
static Type *abstract_declarator(Token **rest, Token *t, Type *ty);
static int   is_typename(Token *t);

/* The REPL's mode (userland/bin/c.c): the entry function's top block puts
 * its variables, functions and types at file scope. */
static int   repl_mode;
typedef struct ReplItem {
    struct ReplItem *next;
    int              kind;   /* REPL_DECL a variable made global, REPL_TEXT text to keep, REPL_RANGE a declaration's place */
    char            *name;
    char            *text;   /* REPL_DECL: "int x;"; REPL_TEXT: the definition; REPL_RANGE: assignments in its place */
    char            *start, *end; /* REPL_RANGE: where the declaration is in the entry's text */
} ReplItem;
enum { REPL_DECL, REPL_TEXT, REPL_RANGE };
static ReplItem *repl_items;
static int       repl_no_show_calls; /* c -e: a call's value is not shown (it printed what it meant to) */
static Token    *repl_decl_start;    /* the declaration statement being read, in the REPL's entry */
static const char *entry_symbol = "main"; /* what _start calls: the REPL's is its own */

/* -- init.c -- */

static Node *lvar_initializer(Token **rest, Token *t, Obj *var);
static void  gvar_initializer(Token **rest, Token *t, Obj *var);

/* -- link.c -- */

typedef struct Sym {
    char *name;
    int   section; /* SEC_* */
    long  offset;
    long  size;
    int   local, common, align;
} Sym;

typedef struct ObjReloc {
    int   section; /* where the address is written: SEC_TEXT (rel32) or SEC_DATA (abs64) */
    long  offset;
    char *label;
    long  addend;
    int   kind;    /* R_REL32, R_ABS64 */
} ObjReloc;

enum { SEC_UNDEF, SEC_TEXT, SEC_RODATA, SEC_DATA, SEC_BSS };
enum { R_REL32, R_ABS64 };

typedef struct Object {
    char     *name;
    Buf       text, rodata, data;
    long      bss_size;
    Sym      *syms;
    int       nsyms, cap_syms;
    ObjReloc *rels;
    int       nrels, cap_rels;
} Object;

static Object *cur_obj;
static Object *new_object(const char *name);
static int     add_sym(Object *o, const char *name, int section, long offset, long size, int local, int align);
static void    add_rel(Object *o, int section, long offset, const char *label, long addend, int kind);
