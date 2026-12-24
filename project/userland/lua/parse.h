/* The tree parse.c builds from a chunk and code.c turns into bytecode, and
 * the tokens lex.c gives the parser.
 *
 * Names are resolved while parsing, because only then are the scopes
 * known: a local is a VarInfo with its slot (and whether a closure took
 * it - then its block must close it), an upvalue an index into the
 * function's list, anything else a field of whatever _ENV is there. Nodes
 * live in an arena of plain memory that goes when the chunk is compiled;
 * the collector is held off meanwhile, since the strings the tree names
 * are reachable only through it. */
#ifndef NYLUA_PARSE_H
#define NYLUA_PARSE_H

#include "lua.h"

/* -- tokens: characters stand for themselves; the rest from 257 -- */
enum {
    TK_AND = 257, TK_BREAK, TK_DO, TK_ELSE, TK_ELSEIF, TK_END, TK_FALSE, TK_FOR, TK_FUNCTION, TK_GOTO, TK_IF,
    TK_IN, TK_LOCAL, TK_NIL, TK_NOT, TK_OR, TK_REPEAT, TK_RETURN, TK_THEN, TK_TRUE, TK_UNTIL, TK_WHILE,
    TK_IDIV, TK_CONCAT, TK_DOTS, TK_EQ, TK_GE, TK_LE, TK_NE, TK_SHL, TK_SHR, TK_DBCOLON, TK_EOS,
    TK_FLT, TK_INT, TK_NAME, TK_STRING
};

typedef struct {
    String *s;
    int64_t i;
    double  n;
} SemInfo;

typedef struct ArenaBlock ArenaBlock;

typedef struct {
    lua_State  *L;
    const char *src, *p, *end;
    const char *tok_start; /* the current token's text, for "near '...'" */
    int         line, lastline;
    int         tok;
    SemInfo     sem;
    int         ahead; /* a token looked at ahead, or TK_EOS + 1 for none */
    SemInfo     ahead_sem;
    const char *ahead_start;
    int         ahead_line;
    String     *source;   /* the chunk's name, as given */
    char        chunkid[200];
    Buf         buf;
    ArenaBlock *arena;
    int         depth;    /* nesting, held below a limit */
} Lex;

void        lex_init(Lex *ls, lua_State *L, const char *src, size_t len, const char *chunkname);
void        lex_next(Lex *ls);
int         lex_lookahead(Lex *ls);
void        lex_error(Lex *ls, const char *msg, int tok) __attribute__((noreturn));
const char *lex_tokname(Lex *ls, int tok, char *out, size_t cap);
void       *arena_alloc(Lex *ls, size_t n);
void        arena_free(Lex *ls);

/* -- the tree -- */

typedef struct Expr     Expr;
typedef struct Stat     Stat;
typedef struct Block    Block;
typedef struct FuncNode FuncNode;

enum { ATTR_NONE, ATTR_CONST, ATTR_CLOSE };

typedef struct VarInfo {
    String *name;
    int     slot;
    uint8_t attrib;
    uint8_t captured;
} VarInfo;

enum {
    E_NIL, E_TRUE, E_FALSE, E_INT, E_FLT, E_STR, E_VARARG, E_FUNC, E_TABLE,
    E_BIN,   /* op: one of OP_ADD .. OP_SHR, OP_EQ .. OP_GE, OP_CONCAT */
    E_UN,    /* op: OP_UNM, OP_BNOT, OP_NOT, OP_LEN */
    E_AND, E_OR,
    E_LOCAL, E_UPVAL, E_GLOBAL, E_INDEX, E_CALL, E_METHOD, E_PAREN
};

struct Expr {
    uint8_t kind;
    uint8_t op;
    int     line;
    union {
        int64_t   i;
        double    n;
        String   *s;
        FuncNode *func;
        VarInfo  *var;
        struct {
            Expr *a, *b;
        } bin; /* also E_INDEX: a the object, b the key; E_UN and E_PAREN: a */
        struct {
            int     idx;
            String *name;
        } up;
        struct {
            String *name;
            Expr   *env; /* where _ENV is: a local or an upvalue */
        } global;
        struct {
            Expr   *fn; /* E_METHOD: the object */
            Expr  **args;
            int     nargs;
            String *name; /* E_METHOD */
        } call;
        struct {
            Expr **keys; /* NULL for an item in the list part */
            Expr **vals;
            int    n, npos;
        } table;
    } u;
};

enum {
    S_EXPR, S_LOCAL, S_ASSIGN, S_DO, S_WHILE, S_REPEAT, S_IF, S_NFOR, S_GFOR, S_LOCALFUNC,
    S_RETURN, S_BREAK, S_GOTO, S_LABEL
};

struct Stat {
    uint8_t kind;
    int     line;
    union {
        Expr *e;
        struct {
            VarInfo **vars;
            int       nvars;
            Expr    **exprs;
            int       nexprs;
        } local;
        struct {
            Expr **targets;
            int    nt;
            Expr **exprs;
            int    ne;
        } assign;
        Block *block;
        struct {
            Expr  *cond;
            Block *body;
        } loop;
        struct {
            Expr  **conds;
            Block **blocks;
            int     n;
            Block  *els;
        } ifs;
        struct {
            int      base; /* the first of three hidden slots */
            VarInfo *var;
            Expr    *start, *limit, *step;
            Block   *body;
        } nfor;
        struct {
            int       base;
            VarInfo **vars;
            int       nvars;
            Expr    **exprs;
            int       ne;
            Block    *body;
        } gfor;
        struct {
            VarInfo  *var;
            FuncNode *f;
        } lfunc;
        struct {
            Expr **exprs;
            int    n;
        } ret;
        String *label;
    } u;
};

struct Block {
    Stat **stats;
    int    n;
    int    level;     /* the slots in use when it starts */
    int    needclose; /* a local of its own was taken by a closure */
};

typedef struct {
    String  *name;
    uint8_t  instack;
    uint16_t idx;
    VarInfo *var; /* instack: the enclosing function's local */
} UpvalInfo;

struct FuncNode {
    int        numparams, is_vararg;
    VarInfo  **params;
    Block     *body;
    int        maxslots;
    UpvalInfo *uv;
    int        nuv, cap_uv;
    int        line, lastline;
    String    *name;
    FuncNode  *parent;
};

/* code.c */
Proto *luaK_compile(Lex *ls, FuncNode *f);

#endif /* NYLUA_PARSE_H */
