/* The syntax tree between js_parse.c and js_compile.c, and the scopes the
 * compiler resolves names in. A tree lives in an arena for as long as one
 * compilation takes, and goes with it. */
#ifndef NYRF_JS_AST_H
#define NYRF_JS_AST_H

#include "js_int.h"

/* Tokens. The operators' numbers are also what N_UNARY, N_BINARY,
 * N_LOGICAL, N_ASSIGN and N_UPDATE keep in op. The keywords and the
 * punctuators are in the same order as js_parse.c's tables of them. */
enum {
    T_EOF, T_NUM, T_STR, T_TEMPLATE, T_REGEXP, T_IDENT, T_PRIVATE,
    T_BREAK, T_CASE, T_CATCH, T_CLASS, T_CONST, T_CONTINUE, T_DEBUGGER, T_DEFAULT, T_DELETE, T_DO, T_ELSE,
    T_EXPORT, T_EXTENDS, T_FINALLY, T_FOR, T_FUNCTION, T_IF, T_IMPORT, T_IN, T_INSTANCEOF, T_NEW, T_RETURN,
    T_SUPER, T_SWITCH, T_THIS, T_THROW, T_TRY, T_TYPEOF, T_VAR, T_VOID, T_WHILE, T_WITH, T_NULL, T_TRUE,
    T_FALSE, T_ENUM,
    T_LBRACE, T_RBRACE, T_LPAREN, T_RPAREN, T_LBRACKET, T_RBRACKET, T_DOT, T_ELLIPSIS, T_SEMI, T_COMMA,
    T_LT, T_GT, T_LE, T_GE, T_EQ, T_NE, T_SEQ, T_SNE, T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT, T_STARSTAR,
    T_INC, T_DEC, T_SHL, T_SAR, T_SHR, T_AMP, T_BAR, T_CARET, T_BANG, T_TILDE, T_ANDAND, T_OROR, T_QQ,
    T_QUESTION, T_QDOT, T_COLON, T_ASSIGN, T_PLUS_EQ, T_MINUS_EQ, T_STAR_EQ, T_SLASH_EQ, T_PERCENT_EQ,
    T_STARSTAR_EQ, T_SHL_EQ, T_SAR_EQ, T_SHR_EQ, T_AMP_EQ, T_BAR_EQ, T_CARET_EQ, T_ANDAND_EQ, T_OROR_EQ,
    T_QQ_EQ, T_ARROW, T_COUNT
};

enum {
    /* expressions */
    N_NUM = 1, N_STR, N_TEMPLATE, N_TAGGED, N_REGEXP, N_IDENT, N_THIS, N_SUPER, N_NEW_TARGET, N_NULL, N_TRUE,
    N_FALSE, N_ARRAY, N_OBJECT, N_PROP, N_FUNC, N_CLASS, N_CMEMBER, N_UNARY, N_UPDATE, N_BINARY, N_LOGICAL,
    N_ASSIGN, N_COND, N_CALL, N_NEW, N_MEMBER, N_INDEX, N_PRIVATE, N_OPTCHAIN, N_SEQ, N_SPREAD, N_YIELD,
    N_AWAIT, N_PRIVATE_IN, N_HOLE,
    /* patterns */
    N_ARRAY_PAT, N_OBJECT_PAT, N_PROP_PAT, N_ASSIGN_PAT, N_REST,
    /* statements */
    N_VAR, N_DECL, N_EXPR, N_BLOCK, N_IF, N_FOR, N_FOR_IN, N_FOR_OF, N_WHILE, N_DO, N_RETURN, N_BREAK,
    N_CONTINUE, N_THROW, N_TRY, N_SWITCH, N_CASE, N_LABEL, N_FUNC_DECL, N_CLASS_DECL, N_EMPTY, N_DEBUGGER,
    N_PROGRAM
};

/* Property kinds, in N_PROP and N_CMEMBER's op. */
enum { PK_INIT, PK_GET, PK_SET, PK_METHOD, PK_SPREAD, PK_PROTO, PK_FIELD, PK_STATIC_BLOCK };

/* Flags. */
#define AF_COMPUTED  1
#define AF_SHORTHAND 2
#define AF_STATIC    4
#define AF_PREFIX    8
#define AF_OPTIONAL  16  /* this link of a chain is ?. */
#define AF_DELEGATE  32  /* yield* */
#define AF_COVERINIT 64  /* {a = 1}: only a pattern may have it */
#define AF_PRIVATE   128 /* a class member named #x */
#define AF_PARENS    256
#define AF_AWAIT     512 /* for await */

/* Declaration kinds, in N_VAR's op. */
enum { D_VAR = 1, D_LET, D_CONST };

typedef struct ast    ast;
typedef struct jbind  jbind;
typedef struct jscope jscope;
typedef struct jfn    jfn;

struct ast {
    uint8_t  kind;
    uint8_t  op;
    uint16_t flags;
    uint32_t line;
    ast     *a, *b, *c, *d;
    ast     *next;
    double   num;
    js_str  *str;  /* a name, a string's value, a pattern, a template part cooked */
    js_str  *str2; /* a regexp's flags, a template part raw */
    jscope  *scope;
    jbind   *bind; /* what an identifier names; NULL: a global */
    jfn     *fn;
};

/* What a name is bound to. */
enum { B_VAR = 1, B_LET, B_CONST, B_FUNC, B_PARAM, B_CLASS, B_CATCH, B_CALLEE, B_THIS, B_ARGS, B_NEWT, B_HOME,
       B_TEMP };

struct jbind {
    js_str  *name;
    uint8_t  kind;
    uint8_t  captured; /* an inner function uses it: it lives in a box */
    uint8_t  global;   /* a script's top level: a property of the global object, or of lex */
    uint8_t  loop;     /* declared by a for (let ...): a fresh box each iteration */
    int      slot;     /* in the frame; -1 until the compiler gives it one */
    jscope  *scope;
    jbind   *next;
};

enum { SC_FUNC = 1, SC_BLOCK, SC_SCRIPT, SC_CATCH, SC_CLASS };

struct jscope {
    jscope *parent;
    jfn    *fn;
    jbind  *binds;
    uint8_t kind;
};

struct jfn {
    jfn     *parent;
    ast     *params; /* N_IDENT, N_ASSIGN_PAT, N_REST, N_ARRAY_PAT, N_OBJECT_PAT */
    ast     *body;   /* statements; or one expression, for a concise arrow */
    js_str  *name;
    uint8_t  kind;   /* FK_* */
    uint8_t  arrow, async_, gen, expr_body, strict, simple, is_script, is_eval;
    uint8_t  uses_args, uses_this, has_direct_super, is_ctor, derived, uses_home;
    uint32_t line;
    jscope  *scope;      /* parameters and var */
    jscope  *body_scope; /* the body's let, const, class and functions */
    jbind   *this_b, *args_b, *newt_b, *home_b, *callee_b;
    jbind  **upv;        /* what each upvalue is, in the defining function */
    int      nupv, upv_cap;
    ast     *fields;     /* a class constructor's: its instance fields, to run at construction */
    ast     *class_node;
    int      nparams;    /* length: the parameters before the first default or rest */
};

/* The parser: the program's tree, or NULL with a SyntaxError pending. The
 * tree's memory is in *arena until js_ast_free(). */
typedef struct js_arena js_arena;
ast  *js_parse(js_rt *rt, const char *src, size_t len, const char *file, int is_eval, js_arena **arena,
               int force_strict);
void *js_arena_alloc(js_rt *rt, js_arena **a, size_t n);
void  js_ast_free(js_rt *rt, js_arena *a);

#endif /* NYRF_JS_AST_H */
