/* The syntax tree between the parser and the compiler.
 *
 * One node shape for everything: a kind, its position, an operator or
 * flags, up to four children, four lists and a piece of text (a name, a
 * string's bytes, a number as written). Nodes come from an arena that is
 * thrown away whole once the code is made; they hold no Python objects,
 * which the compiler makes as it goes. */
#ifndef PY_AST_H
#define PY_AST_H

#include "py.h"

typedef struct Node Node;

typedef struct {
    Node **v;
    int    n, cap;
} NodeList;

enum {
    /* expressions */
    E_NAME = 1, E_INT, E_FLOAT, E_IMAG, E_STR, E_BYTES, E_NONE, E_TRUE, E_FALSE, E_ELLIPSIS, E_JOINED, E_FORMATTED,
    E_TUPLE, E_LIST, E_SET, E_DICT, E_BINOP, E_UNARY, E_NOT, E_AND, E_OR, E_COMPARE, E_CALL, E_KEYWORD, E_ATTR,
    E_SUBSCRIPT, E_SLICE, E_STARRED, E_DOUBLESTAR, E_LAMBDA, E_IFEXP, E_LISTCOMP, E_SETCOMP, E_GENEXP, E_DICTCOMP,
    E_COMPFOR, E_YIELD, E_YIELDFROM, E_NAMEDEXPR, E_ARGS, E_ARG, E_AWAIT,
    /* statements */
    S_EXPR, S_ASSIGN, S_AUGASSIGN, S_ANNASSIGN, S_DEL, S_PASS, S_BREAK, S_CONTINUE, S_RETURN, S_RAISE, S_GLOBAL,
    S_NONLOCAL, S_IF, S_WHILE, S_FOR, S_TRY, S_HANDLER, S_WITH, S_WITHITEM, S_FUNCDEF, S_CLASSDEF, S_IMPORT,
    S_IMPORTFROM, S_ALIAS, S_ASSERT, S_MATCH, S_CASE,
    /* match patterns */
    P_VALUE, P_SINGLETON, P_CAPTURE, P_WILDCARD, P_SEQUENCE, P_STAR, P_MAPPING, P_CLASS, P_OR, P_AS
};

/* Comparison operators beyond CMP_LT..CMP_GE. */
enum { CMPX_IN = 6, CMPX_NOTIN, CMPX_IS, CMPX_ISNOT };

struct Scope;

struct Node {
    int           kind;
    int           line, col;
    int           op;
    int           flag;
    Node         *a, *b, *c, *d;
    NodeList      list, list2, list3, list4;
    const char   *str;  /* a name, a string's bytes, a number's text */
    int64_t       slen;
    const char   *str2; /* import ... as str2 */
    int          *ops;  /* E_COMPARE: one per comparison */
    struct Scope *scope;
};

/* The parser: source text to a module's statements, or one expression
 * (MODE_EVAL). NULL with a SyntaxError raised if it is not Python. */
typedef struct Arena Arena;
Arena *arena_new(void);
void   arena_free(Arena *a);
Node  *parse_source(Arena *ar, const char *src, int64_t n, V filename, int mode);
Node  *node_new(Arena *ar, int kind, int line, int col);
void   nl_push(Arena *ar, NodeList *l, Node *n);
char  *arena_strdup(Arena *ar, const char *s, int64_t n);

/* Set when parsing failed only because the text stopped early (an open
 * bracket, an unfinished block): the REPL asks for another line. */
extern int parse_incomplete;

#endif /* PY_AST_H */
