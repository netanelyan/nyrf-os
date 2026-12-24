/* as: x86-64 assembly, in Intel syntax, into a program nyrf runs.
 *
 *   as [-o out] file.asm       a program: its entry is _start
 *   as -c [-o file.o] file.asm an object, to link with C: cc main.c file.o
 *   as -l ...                  and a listing: each line's address and bytes
 *
 * The syntax is NASM's, the part programs use: labels (name:, and .local
 * ones under the last), section .text, .data, .rodata and .bss, global
 * and extern, NAME equ expression, db dw dd dq with numbers, strings and
 * expressions, resb resw resd resq, times, align; expressions with
 * + - * / % << >> & | ^ ~ ( ) and $ for here, $$ for the section's start;
 * memory as [base + index*scale + disp], with byte, word, dword or qword
 * before it when the size is not plain from a register. [label] is
 * relative to rip, so a program does not care where it is.
 *
 * The instructions: mov movzx movsx movsxd lea add sub adc sbb and or xor
 * cmp test inc dec neg not mul imul div idiv shl sal shr sar rol ror push
 * pop call ret jmp, every jcc, setcc and cmovcc, xchg, cqo cdq cdqe cwde,
 * leave nop int int3 syscall hlt ud2, movs stos lods with rep; and of
 * SSE, the scalar moves and arithmetic: movsd movss movq movd addsd subsd
 * mulsd divsd sqrtsd minsd maxsd (and the ss ones), cvtsi2sd cvttsd2si
 * cvtsd2ss cvtss2sd (and the ss ones), ucomisd comisd ucomiss comiss,
 * xorpd xorps andpd movaps movapd pxor.
 *
 * Two passes: the first finds where every label is, the second writes the
 * bytes; what the first chose - a short immediate or displacement, or a
 * long one when a value was not known yet - the second keeps. The bytes
 * go into an object as cc's do (cc/object.c), and its linker writes the
 * ELF file.
 *
 * On nyrf a program asks the kernel for things with int 0x80: the call's
 * number in rax (1 write, 0 exit, ... - include/kernel/proc.h), its
 * arguments in rdi, rsi and rdx. A function called from C gets its
 * arguments on the stack, the first at [rsp + 8], and returns in rax
 * (cc.h says how cc calls). /usr/src/hello.asm is an example. */

#include <nyrf.h>

/* cc's parts are shared with cc, which uses more of them than as does. */
#pragma GCC diagnostic ignored "-Wunused-function"

#ifndef CC_ROOT
#define CC_ROOT ""
#endif

#include "cc/cc.h"
#include "cc/util.c"
#include "cc/object.c"

/* /bin's C library has no ctype.h and no strcasecmp: these are as's own. */
static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int is_hex_digit(int c)
{
    return is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'f');
}

static int ci_ncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const int x = lower((unsigned char)a[i]), y = lower((unsigned char)b[i]);
        if (x != y || x == 0) {
            return x - y;
        }
    }
    return 0;
}

static int ci_cmp(const char *a, const char *b)
{
    return ci_ncmp(a, b, (size_t)-1);
}

/* -- the source: lines, and the place of an error -- */

static const char *src_name;
static char       *src_text;
static int         line_no;
static char       *line_start; /* the current line, for the caret */
static const char *line_copy;  /* the same, as it is being read: where the scanner's pointers point */
static int         as_errors;

static void as_error(const char *at, const char *fmt, ...)
{
    char    msg[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    const int col = at != NULL && line_copy != NULL && at >= line_copy && at <= line_copy + strlen(line_copy)
                        ? (int)(at - line_copy) + 1
                        : 1;
    printf("%s%s:%d:%d:%s %serror:%s %s\n", colour ? "\x1b[1m" : "", src_name, line_no, col, colour ? "\x1b[0m" : "",
           colour ? "\x1b[1;31m" : "", colour ? "\x1b[0m" : "", msg);
    const char *e = line_start;
    while (*e && *e != '\n') {
        e++;
    }
    printf("%5d | %.*s\n      | ", line_no, (int)(e - line_start), line_start);
    for (const char *c = line_start; c < line_start + col - 1 && c < e; c++) {
        putchar(*c == '\t' ? '\t' : ' ');
    }
    printf("%s^%s\n", colour ? "\x1b[32m" : "", colour ? "\x1b[0m" : "");
    if (++as_errors >= 20) {
        printf("as: too many errors; stopping\n");
        exit(1);
    }
}

/* -- labels -- */

typedef struct {
    char *name;
    int   section; /* SEC_*, or 0 for an equ, or -1 for an extern */
    long  offset;  /* in its section; an equ's value */
    int   defined, global, pure;
} Label;

static Map    labels;
static char   last_global[128];
static int    pass;
static int    cur_sec = SEC_TEXT;
static Buf    secs[5];
static long   bss_size;
static Object *obj;
static int    listing;

static long here_off(void)
{
    return cur_sec == SEC_BSS ? bss_size : secs[cur_sec].n;
}

static Label *label(const char *name, int create)
{
    Label *l = map_get(&labels, name);
    if (l == NULL && create) {
        l       = xalloc(sizeof(Label));
        l->name = xstrdup(name);
        map_put(&labels, l->name, l);
    }
    return l;
}

/* .local is last_global.local */
static char *full_name(const char *s, int n)
{
    if (s[0] == '.' && n > 1 && last_global[0] != '\0') {
        return format("%s%.*s", last_global, n, s);
    }
    return xstrndup(s, n);
}

/* -- values: a number, maybe plus one label's address -- */

typedef struct {
    long   val;
    Label *sym;     /* an address still to be added (a relocation if not known here) */
    int    unknown; /* in the first pass, something not defined yet */
    int    base, index, scale; /* in [ ]: the registers, -1 if none */
    int    impure;  /* a label went into it: not a plain constant */
} Val;

/* registers: name, number, size (1 2 4 8, or 16 for xmm), and for bytes, whether it is ah-like or needs a REX */
typedef struct {
    const char *name;
    int         num, size, high8, rex8;
} Reg;

static const Reg regs[] = {
    { "rax", 0, 8, 0, 0 },  { "rcx", 1, 8, 0, 0 },  { "rdx", 2, 8, 0, 0 },   { "rbx", 3, 8, 0, 0 },   { "rsp", 4, 8, 0, 0 },   { "rbp", 5, 8, 0, 0 },
    { "rsi", 6, 8, 0, 0 },  { "rdi", 7, 8, 0, 0 },  { "r8", 8, 8, 0, 0 },    { "r9", 9, 8, 0, 0 },    { "r10", 10, 8, 0, 0 },  { "r11", 11, 8, 0, 0 },
    { "r12", 12, 8, 0, 0 }, { "r13", 13, 8, 0, 0 }, { "r14", 14, 8, 0, 0 },  { "r15", 15, 8, 0, 0 },  { "eax", 0, 4, 0, 0 },   { "ecx", 1, 4, 0, 0 },
    { "edx", 2, 4, 0, 0 },  { "ebx", 3, 4, 0, 0 },  { "esp", 4, 4, 0, 0 },   { "ebp", 5, 4, 0, 0 },   { "esi", 6, 4, 0, 0 },   { "edi", 7, 4, 0, 0 },
    { "r8d", 8, 4, 0, 0 },  { "r9d", 9, 4, 0, 0 },  { "r10d", 10, 4, 0, 0 }, { "r11d", 11, 4, 0, 0 }, { "r12d", 12, 4, 0, 0 }, { "r13d", 13, 4, 0, 0 },
    { "r14d", 14, 4, 0, 0 }, { "r15d", 15, 4, 0, 0 }, { "ax", 0, 2, 0, 0 },  { "cx", 1, 2, 0, 0 },    { "dx", 2, 2, 0, 0 },    { "bx", 3, 2, 0, 0 },
    { "sp", 4, 2, 0, 0 },   { "bp", 5, 2, 0, 0 },   { "si", 6, 2, 0, 0 },    { "di", 7, 2, 0, 0 },    { "r8w", 8, 2, 0, 0 },   { "r9w", 9, 2, 0, 0 },
    { "r10w", 10, 2, 0, 0 }, { "r11w", 11, 2, 0, 0 }, { "r12w", 12, 2, 0, 0 }, { "r13w", 13, 2, 0, 0 }, { "r14w", 14, 2, 0, 0 }, { "r15w", 15, 2, 0, 0 },
    { "al", 0, 1, 0, 0 },   { "cl", 1, 1, 0, 0 },   { "dl", 2, 1, 0, 0 },    { "bl", 3, 1, 0, 0 },    { "ah", 4, 1, 1, 0 }, { "ch", 5, 1, 1, 0 },
    { "dh", 6, 1, 1, 0 }, { "bh", 7, 1, 1, 0 }, { "spl", 4, 1, 0, 1 }, { "bpl", 5, 1, 0, 1 }, { "sil", 6, 1, 0, 1 },
    { "dil", 7, 1, 0, 1 }, { "r8b", 8, 1, 0, 0 }, { "r9b", 9, 1, 0, 0 }, { "r10b", 10, 1, 0, 0 }, { "r11b", 11, 1, 0, 0 }, { "r12b", 12, 1, 0, 0 },
    { "r13b", 13, 1, 0, 0 }, { "r14b", 14, 1, 0, 0 }, { "r15b", 15, 1, 0, 0 },
    { "xmm0", 0, 16, 0, 0 }, { "xmm1", 1, 16, 0, 0 }, { "xmm2", 2, 16, 0, 0 }, { "xmm3", 3, 16, 0, 0 }, { "xmm4", 4, 16, 0, 0 }, { "xmm5", 5, 16, 0, 0 },
    { "xmm6", 6, 16, 0, 0 }, { "xmm7", 7, 16, 0, 0 }, { "xmm8", 8, 16, 0, 0 }, { "xmm9", 9, 16, 0, 0 }, { "xmm10", 10, 16, 0, 0 }, { "xmm11", 11, 16, 0, 0 },
    { "xmm12", 12, 16, 0, 0 }, { "xmm13", 13, 16, 0, 0 }, { "xmm14", 14, 16, 0, 0 }, { "xmm15", 15, 16, 0, 0 },
};

static const Reg *find_reg(const char *s, int n)
{
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        if ((int)strlen(regs[i].name) == n && ci_ncmp(regs[i].name, s, (size_t)n) == 0) {
            return &regs[i];
        }
    }
    return NULL;
}

static int is_word_char(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$' ||
           c == '@' || c == '?';
}

static const char *p; /* the scanner's place in the line */
static long        stmt_start; /* $: where this statement starts in its section */

static void spaces(void)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
}

static Val expr(int in_mem);

static Val val_const(long v)
{
    Val r;
    memset(&r, 0, sizeof(r));
    r.val  = v;
    r.base = r.index = -1;
    return r;
}

static Val primary(int in_mem)
{
    spaces();
    const char *at = p;
    if (*p == '(') {
        p++;
        Val v = expr(in_mem);
        spaces();
        if (*p != ')') {
            as_error(p, "')' was expected");
        } else {
            p++;
        }
        return v;
    }
    if (*p == '-') {
        p++;
        Val v = primary(in_mem);
        if (v.sym != NULL || v.base >= 0) {
            as_error(at, "a label or a register cannot be negated");
        }
        v.val = -v.val;
        return v;
    }
    if (*p == '~') {
        p++;
        Val v = primary(in_mem);
        v.val = ~v.val;
        return v;
    }
    if (*p == '+') {
        p++;
        return primary(in_mem);
    }
    if (*p == '\'' || *p == '"' || *p == '`') {
        /* a character constant: its bytes, little-endian */
        const char q = *p++;
        long       v = 0;
        int        k = 0;
        while (*p && *p != q) {
            int c = (unsigned char)*p++;
            if (c == '\\' && q == '`' && *p) {
                c = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == '0' ? 0 : *p;
                p++;
            }
            if (k < 8) {
                v |= (long)c << (8 * k++);
            }
        }
        if (*p == q) {
            p++;
        }
        return val_const(v);
    }
    if (*p >= '0' && *p <= '9') {
        long v = 0;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            while (is_hex_digit((unsigned char)*p) || *p == '_') {
                if (*p != '_') {
                    v = v * 16 + (is_digit((unsigned char)*p) ? *p - '0' : (*p | 32) - 'a' + 10);
                }
                p++;
            }
        } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B') && (p[2] == '0' || p[2] == '1')) {
            p += 2;
            while (*p == '0' || *p == '1' || *p == '_') {
                if (*p != '_') {
                    v = v * 2 + (*p - '0');
                }
                p++;
            }
        } else {
            /* decimal, or NASM's 0FFh hex */
            const char *q = p;
            while (is_hex_digit((unsigned char)*q)) {
                q++;
            }
            if (*q == 'h' || *q == 'H') {
                for (; p < q; p++) {
                    v = v * 16 + (is_digit((unsigned char)*p) ? *p - '0' : (*p | 32) - 'a' + 10);
                }
                p++;
            } else {
                while (is_digit((unsigned char)*p) || *p == '_') {
                    if (*p != '_') {
                        v = v * 10 + (*p - '0');
                    }
                    p++;
                }
            }
        }
        return val_const(v);
    }
    if (*p == '$' && p[1] == '$') {
        p += 2;
        Val v = val_const(0);
        Label *l = label(format(".section.%d", cur_sec), 1);
        l->section = cur_sec, l->offset = 0, l->defined = 1;
        if (pass == 2) {
            add_sym(obj, format(".A.%s", l->name), cur_sec, 0, 0, 1, 1);
        }
        v.sym    = l;
        v.impure = 1;
        return v;
    }
    if (*p == '$' && !is_word_char(p[1])) {
        p++;
        Val    v = val_const(0);
        Label *l = label(format(".here.%d.%ld", cur_sec, stmt_start), 1);
        l->section = cur_sec, l->offset = stmt_start, l->defined = 1;
        if (pass == 2) {
            add_sym(obj, format(".A.%s", l->name), cur_sec, stmt_start, 0, 1, 1);
        }
        v.sym    = l;
        v.impure = 1;
        return v;
    }
    if (is_word_char(*p)) {
        const char *s = p;
        while (is_word_char(*p)) {
            p++;
        }
        const int  n = (int)(p - s);
        const Reg *r = find_reg(s, n);
        if (r != NULL) {
            if (!in_mem || r->size == 16 || r->size == 1 || r->size == 2) {
                as_error(s, "a register cannot be part of a value here");
                return val_const(0);
            }
            Val v  = val_const(0);
            v.base = r->num | (r->size == 4 ? 0x100 : 0); /* a 32-bit one, marked, for the address-size prefix */
            return v;
        }
        if (n == 3 && ci_ncmp(s, "rel", 3) == 0 && in_mem) {
            return primary(in_mem); /* [rel x]: they all are */
        }
        char  *name = full_name(s, n);
        Label *l    = label(name, 1);
        Val    v    = val_const(0);
        v.impure    = 1;
        if (l->defined && l->section == 0) {
            v.val    = l->offset; /* an equ */
            v.impure = !l->pure;
            return v;
        }
        if (!l->defined && l->section != -1) {
            v.unknown = 1;
            if (pass == 2) {
                as_error(s, "'%s' is not defined (extern it if it is in another file)", name);
            }
        }
        v.sym = l;
        return v;
    }
    as_error(at, "a value was expected");
    if (*p) {
        p++;
    }
    return val_const(0);
}

static Val combine(Val a, Val b, int op, const char *at)
{
    if (op == '+' || op == '-') {
        Val r = a;
        if (op == '-' && b.base >= 0) {
            as_error(at, "a register cannot be subtracted");
        }
        r.val     = op == '+' ? a.val + b.val : a.val - b.val;
        r.unknown = a.unknown | b.unknown;
        r.impure  = a.impure | b.impure;
        if (b.sym != NULL) {
            if (op == '+') {
                if (a.sym != NULL) {
                    as_error(at, "two addresses cannot be added");
                }
                r.sym = b.sym;
            } else if (a.sym != NULL && a.sym->defined && b.sym->defined && a.sym->section == b.sym->section) {
                /* a - b in one section: how far apart, a number */
                r.val += a.sym->offset - b.sym->offset;
                r.sym = NULL;
            } else if (a.unknown || b.unknown) {
                r.sym = NULL;
            } else {
                as_error(at, "an address less one in another section");
            }
        }
        /* registers in [ ] */
        if (b.base >= 0) {
            if (r.base < 0) {
                r.base = b.base;
            } else if (r.index < 0) {
                r.index = b.base, r.scale = 1;
            } else {
                as_error(at, "too many registers in an address");
            }
        }
        if (b.index >= 0) {
            if (r.index >= 0) {
                as_error(at, "two index registers in an address");
            }
            r.index = b.index, r.scale = b.scale;
        }
        return r;
    }
    /* reg * scale */
    if (op == '*' && (a.base >= 0 || b.base >= 0)) {
        Val reg = a.base >= 0 ? a : b, k = a.base >= 0 ? b : a;
        if (k.sym != NULL || k.base >= 0 || (k.val != 1 && k.val != 2 && k.val != 4 && k.val != 8)) {
            as_error(at, "a register's scale is 1, 2, 4 or 8");
        }
        Val r   = val_const(0);
        r.index = reg.base;
        r.scale = (int)k.val;
        return r;
    }
    if (a.sym != NULL || b.sym != NULL || a.base >= 0 || b.base >= 0) {
        as_error(at, "only + and - go with an address");
    }
    Val r     = a;
    r.unknown = a.unknown | b.unknown;
    r.impure  = a.impure | b.impure;
    switch (op) {
    case '*': r.val = a.val * b.val; break;
    case '/': r.val = b.val != 0 ? a.val / b.val : (as_error(at, "a division by zero"), 0); break;
    case '%': r.val = b.val != 0 ? a.val % b.val : (as_error(at, "a division by zero"), 0); break;
    case '<': r.val = a.val << b.val; break;
    case '>': r.val = a.val >> b.val; break;
    case '&': r.val = a.val & b.val; break;
    case '|': r.val = a.val | b.val; break;
    case '^': r.val = a.val ^ b.val; break;
    default: break;
    }
    return r;
}

/* precedence climbing: | ^ & << >> + - * / % */
static int op_prec(int *op)
{
    spaces();
    switch (*p) {
    case '|': *op = '|'; return 1;
    case '^': *op = '^'; return 2;
    case '&': *op = '&'; return 3;
    case '<': if (p[1] == '<') { *op = '<'; return 4; } return 0;
    case '>': if (p[1] == '>') { *op = '>'; return 4; } return 0;
    case '+': *op = '+'; return 5;
    case '-': *op = '-'; return 5;
    case '*': *op = '*'; return 6;
    case '/': *op = '/'; return 6;
    case '%': *op = '%'; return 6;
    default: return 0;
    }
}

static Val binary(int min_prec, int in_mem)
{
    Val l = primary(in_mem);
    for (;;) {
        int       op;
        const int prec = op_prec(&op);
        if (prec == 0 || prec < min_prec) {
            return l;
        }
        const char *at = p;
        p += (op == '<' || op == '>') ? 2 : 1;
        Val r = binary(prec + 1, in_mem);
        l     = combine(l, r, op, at);
    }
}

static Val expr(int in_mem)
{
    return binary(1, in_mem);
}

/* -- operands -- */

enum { O_NONE, O_REG, O_XMM, O_MEM, O_IMM };

typedef struct {
    int         kind;
    int         reg, size, high8, rex8;
    Val         v; /* the immediate, or the memory's displacement and registers */
    int         addr32;
    const char *at;
} Op;

static int size_word(void)
{
    static const struct {
        const char *w;
        int         size;
    } sw[] = { { "byte", 1 }, { "word", 2 }, { "dword", 4 }, { "qword", 8 }, { "oword", 16 }, { "xmmword", 16 } };
    spaces();
    for (unsigned i = 0; i < sizeof(sw) / sizeof(sw[0]); i++) {
        const int n = (int)strlen(sw[i].w);
        if (ci_ncmp(p, sw[i].w, (size_t)n) == 0 && !is_word_char(p[n])) {
            p += n;
            spaces();
            if (ci_ncmp(p, "ptr", 3) == 0 && !is_word_char(p[3])) {
                p += 3;
            }
            return sw[i].size;
        }
    }
    return 0;
}

static Op operand(void)
{
    Op o;
    memset(&o, 0, sizeof(o));
    spaces();
    o.at          = p;
    const int sz  = size_word();
    spaces();
    if (*p == '[') {
        p++;
        o.kind = O_MEM;
        o.size = sz;
        o.v    = expr(1);
        spaces();
        if (*p != ']') {
            as_error(p, "']' was expected");
        } else {
            p++;
        }
        if ((o.v.base >= 0 && (o.v.base & 0x100)) || (o.v.index >= 0 && (o.v.index & 0x100))) {
            o.addr32 = 1;
        }
        if (o.v.base >= 0) {
            o.v.base &= 15;
        }
        if (o.v.index >= 0) {
            o.v.index &= 15;
        }
        return o;
    }
    const char *s = p;
    while (is_word_char(*p)) {
        p++;
    }
    const Reg *r = find_reg(s, (int)(p - s));
    spaces();
    if (r != NULL && (*p == ',' || *p == '\0' || *p == ';' || *p == '\n')) {
        o.kind  = r->size == 16 ? O_XMM : O_REG;
        o.reg   = r->num;
        o.size  = r->size == 16 ? 16 : r->size;
        o.high8 = r->high8;
        o.rex8  = r->rex8;
        return o;
    }
    p      = s;
    o.kind = O_IMM;
    o.size = sz;
    o.v    = expr(0);
    return o;
}

/* -- emitting -- */

static int *choices;
static int  nchoices, cap_choices, stmt_index, choice_slot;

/* What the first pass chose for this statement - up to four choices in
 * one, each in a slot of its own - kept for the second. */
static int choose(int want)
{
    const int at = stmt_index * 4 + (choice_slot < 3 ? choice_slot++ : 3);
    if (pass == 1) {
        if (at >= cap_choices) {
            cap_choices = cap_choices ? cap_choices * 2 : 4096;
            while (cap_choices <= at) {
                cap_choices *= 2;
            }
            int *g      = calloc((size_t)cap_choices, sizeof(int));
            if (nchoices > 0) {
                memcpy(g, choices, sizeof(int) * (size_t)nchoices);
            }
            free(choices);
            choices = g;
        }
        choices[at] = want;
        if (at >= nchoices) {
            nchoices = at + 1;
        }
        return want;
    }
    return at < nchoices ? choices[at] : want;
}

static void out(int b)
{
    if (cur_sec == SEC_BSS) {
        if (b != 0) {
            as_error(NULL, "bytes other than zeroes in .bss");
        }
        bss_size++;
        return;
    }
    const char c = (char)b;
    buf_add(&secs[cur_sec], &c, 1);
}

static void out32(uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        out((int)(v >> (8 * i)) & 0xFF);
    }
}

static void out_n(uint64_t v, int n)
{
    for (int i = 0; i < n; i++) {
        out((int)(v >> (8 * i)) & 0xFF);
    }
}

/* A value of n bytes here, with a relocation if it is an address: rel for an offset from the end of an instruction. */
static void out_value(Val *v, int n, int rel, int tail)
{
    const long at = here_off();
    if (pass == 1 || v->sym == NULL) {
        if (rel && pass == 2 && v->sym == NULL) {
            out_n((uint64_t)v->val, n);
            return;
        }
        if (pass == 2 && n < 8 && v->sym == NULL && !rel) {
            const long lim = n == 1 ? 0xFF : n == 2 ? 0xFFFF : 0xFFFFFFFFL;
            if (v->val > lim || v->val < -(lim / 2) - 1) {
                as_error(NULL, "the value %ld does not fit in %d byte%s", v->val, n, n == 1 ? "" : "s");
            }
        }
        out_n((uint64_t)v->val, n);
        return;
    }
    Label *l = v->sym;
    if (rel && l->defined && l->section == cur_sec && l->section != -1) {
        /* to a place in this section: known now */
        const long d = l->offset + v->val - (at + n + tail);
        out_n((uint64_t)d, n);
        return;
    }
    if (l->defined && l->section == 0) {
        out_n((uint64_t)(l->offset + v->val), n);
        return;
    }
    if (rel && n != 4) {
        as_error(NULL, "a relative address must be 32 bits");
    }
    if (!rel && n != 4 && n != 8) {
        as_error(NULL, "an address must be 32 or 64 bits");
    }
    /* for the linker: the label, as a symbol of this object or another's */
    const char *sym = l->name;
    if (l->defined && !l->global) {
        sym = format(".A.%s", l->name); /* this file's own */
    }
    add_rel(obj, cur_sec, at, sym, v->val - (rel ? n + tail : 0), rel ? R_REL32 : n == 8 ? R_ABS64 : R_ABS32);
    out_n(0, n);
}

static int fits8(Val *v)
{
    return v->sym == NULL && !v->unknown && !v->impure && v->val >= -128 && v->val <= 127;
}

/* prefixes, REX, the opcode, then ModRM (and SIB and displacement) for reg
 * and rm, which is a register or memory; tail: the immediate's bytes after. */
static void emit_rm(int pfx, int w, uint32_t op, int oplen, int reg, int reg_rex8, Op *rm, int tail)
{
    const int size16 = 0;
    (void)size16;
    if (rm->kind == O_MEM && rm->addr32) {
        out(0x67);
    }
    if (pfx) {
        out(pfx);
    }
    int rex = 0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0);
    int force = reg_rex8;
    if (rm->kind == O_REG || rm->kind == O_XMM) {
        rex |= (rm->reg & 8) ? 1 : 0;
        force |= rm->rex8;
    } else {
        if (rm->v.base >= 0 && (rm->v.base & 8)) {
            rex |= 1;
        }
        if (rm->v.index >= 0 && (rm->v.index & 8)) {
            rex |= 2;
        }
    }
    if (rex != 0x40 || force) {
        if (rm->high8) {
            as_error(rm->at, "ah, bh, ch and dh cannot be used with a REX prefix");
        }
        out(rex);
    }
    for (int i = oplen - 1; i >= 0; i--) {
        out((int)(op >> (8 * i)) & 0xFF);
    }
    const int r = reg & 7;
    if (rm->kind == O_REG || rm->kind == O_XMM) {
        out(0xC0 | r << 3 | (rm->reg & 7));
        return;
    }
    Val *v = &rm->v;
    if (v->base < 0 && v->index < 0) {
        /* [label] or [number]: rip-relative for a label, absolute for a number */
        if (v->sym != NULL || v->unknown) {
            out(0x05 | r << 3);
            out_value(v, 4, 1, tail);
        } else {
            out(0x04 | r << 3);
            out(0x25);
            out_value(v, 4, 0, 0);
        }
        return;
    }
    const int base  = v->base, index = v->index;
    const int short_ok = choose(fits8(v) && v->sym == NULL);
    int       mod;
    if (base >= 0 && v->val == 0 && v->sym == NULL && !v->unknown && (base & 7) != 5) {
        mod = 0;
    } else if (short_ok) {
        mod = 1;
    } else {
        mod = 2;
    }
    if (base < 0) {
        /* [index*scale + disp32] */
        out(0x04 | r << 3);
        const int ss = rm->v.scale == 8 ? 3 : rm->v.scale == 4 ? 2 : rm->v.scale == 2 ? 1 : 0;
        out(ss << 6 | (index & 7) << 3 | 5);
        out_value(v, 4, 0, 0);
        return;
    }
    if (index >= 0 || (base & 7) == 4) {
        if (index == 4) {
            as_error(rm->at, "rsp cannot be an index");
        }
        out(mod << 6 | r << 3 | 4);
        const int ss = index < 0 ? 0 : rm->v.scale == 8 ? 3 : rm->v.scale == 4 ? 2 : rm->v.scale == 2 ? 1 : 0;
        out(ss << 6 | (index < 0 ? 4 : index & 7) << 3 | (base & 7));
    } else {
        out(mod << 6 | r << 3 | (base & 7));
    }
    if (mod == 1) {
        out_value(v, 1, 0, 0);
    } else if (mod == 2) {
        out_value(v, 4, 0, 0);
    }
}

/* -- the instructions -- */

static int cond_code(const char *s)
{
    static const struct {
        const char *n;
        int         cc;
    } cc[] = { { "o", 0 },  { "no", 1 },  { "b", 2 },   { "c", 2 },    { "nae", 2 }, { "ae", 3 },  { "nb", 3 },
               { "nc", 3 }, { "e", 4 },   { "z", 4 },   { "ne", 5 },   { "nz", 5 },  { "be", 6 },  { "na", 6 },
               { "a", 7 },  { "nbe", 7 }, { "s", 8 },   { "ns", 9 },   { "p", 10 },  { "pe", 10 }, { "np", 11 },
               { "po", 11 }, { "l", 12 }, { "nge", 12 }, { "ge", 13 }, { "nl", 13 }, { "le", 14 }, { "ng", 14 },
               { "g", 15 }, { "nle", 15 } };
    for (unsigned i = 0; i < sizeof(cc) / sizeof(cc[0]); i++) {
        if (ci_cmp(s, cc[i].n) == 0) {
            return cc[i].cc;
        }
    }
    return -1;
}

static void need(int n, int got, const char *mn, const char *at)
{
    if (n != got) {
        as_error(at, "%s takes %d operand%s, not %d", mn, n, n == 1 ? "" : "s", got);
    }
}

/* the size of a two-operand instruction: a register's, or the memory's as said */
static int op_size(Op *a, Op *b, const char *mn)
{
    int s = 0;
    if (a->kind == O_REG) {
        s = a->size;
    } else if (b != NULL && b->kind == O_REG) {
        s = b->size;
    } else if (a->kind == O_MEM && a->size) {
        s = a->size;
    } else if (b != NULL && b->kind == O_MEM && b->size) {
        s = b->size;
    }
    if (a->kind == O_MEM && a->size && s && a->size != s) {
        as_error(a->at, "%s: the operands' sizes do not agree", mn);
    }
    if (s == 0) {
        as_error(a->at, "%s: say the size (byte, word, dword or qword)", mn);
        s = 8;
    }
    return s;
}

static int pfx_for(int size)
{
    return size == 2 ? 0x66 : 0;
}

static void alu(int n, Op *a, Op *b, const char *mn)
{
    const int s = op_size(a, b, mn);
    const int w = s == 8;
    if (b->kind == O_IMM) {
        if (a->kind != O_REG && a->kind != O_MEM) {
            as_error(a->at, "%s needs a register or memory first", mn);
        }
        if (s == 1) {
            emit_rm(0, 0, 0x80, 1, n, 0, a, 1);
            out_value(&b->v, 1, 0, 0);
        } else if (choose(fits8(&b->v))) {
            emit_rm(pfx_for(s), w, 0x83, 1, n, 0, a, 1);
            out_value(&b->v, 1, 0, 0);
        } else {
            const int isz = s == 2 ? 2 : 4;
            emit_rm(pfx_for(s), w, 0x81, 1, n, 0, a, isz);
            out_value(&b->v, isz, 0, 0);
        }
        return;
    }
    if (b->kind == O_REG) {
        emit_rm(pfx_for(s), w, (uint32_t)(n * 8 + (s == 1 ? 0 : 1)), 1, b->reg, b->rex8, a, 0);
        return;
    }
    if (a->kind == O_REG && b->kind == O_MEM) {
        emit_rm(pfx_for(s), w, (uint32_t)(n * 8 + (s == 1 ? 2 : 3)), 1, a->reg, a->rex8, b, 0);
        return;
    }
    as_error(a->at, "%s: these operands do not go together", mn);
}

static void mov(Op *a, Op *b)
{
    if (a->kind == O_XMM || b->kind == O_XMM) {
        as_error(a->at, "mov with an xmm register: movq, movd, movsd or movss");
        return;
    }
    const int s = op_size(a, b, "mov");
    const int w = s == 8;
    if (b->kind == O_IMM) {
        if (a->kind == O_REG) {
            if (s == 8) {
                /* a 64-bit constant: as short as it can be */
                const int form = choose(b->v.sym == NULL && !b->v.unknown && !b->v.impure
                                            ? (b->v.val >= 0 && b->v.val <= 0xFFFFFFFFL ? 1 : b->v.val == (int)b->v.val ? 2 : 3)
                                            : 2);
                if (form == 1) {
                    if (a->reg & 8) {
                        out(0x41);
                    }
                    out(0xB8 + (a->reg & 7));
                    out_value(&b->v, 4, 0, 0);
                } else if (form == 2) {
                    emit_rm(0, 1, 0xC7, 1, 0, 0, a, 4);
                    out_value(&b->v, 4, 0, 0);
                } else {
                    out(0x48 | ((a->reg & 8) ? 1 : 0));
                    out(0xB8 + (a->reg & 7));
                    out_value(&b->v, 8, 0, 0);
                }
                return;
            }
            if (s == 1) {
                if ((a->reg & 8) || a->rex8) {
                    out(0x40 | ((a->reg & 8) ? 1 : 0));
                }
                out(0xB0 + (a->reg & 7));
                out_value(&b->v, 1, 0, 0);
                return;
            }
            if (s == 2) {
                out(0x66);
            }
            if (a->reg & 8) {
                out(0x41);
            }
            out(0xB8 + (a->reg & 7));
            out_value(&b->v, s == 2 ? 2 : 4, 0, 0);
            return;
        }
        if (s == 1) {
            emit_rm(0, 0, 0xC6, 1, 0, 0, a, 1);
            out_value(&b->v, 1, 0, 0);
        } else {
            const int isz = s == 2 ? 2 : 4;
            emit_rm(pfx_for(s), w, 0xC7, 1, 0, 0, a, isz);
            out_value(&b->v, isz, 0, 0);
        }
        return;
    }
    if (b->kind == O_REG) {
        emit_rm(pfx_for(s), w, s == 1 ? 0x88 : 0x89, 1, b->reg, b->rex8, a, 0);
        return;
    }
    if (a->kind == O_REG && b->kind == O_MEM) {
        emit_rm(pfx_for(s), w, s == 1 ? 0x8A : 0x8B, 1, a->reg, a->rex8, b, 0);
        return;
    }
    as_error(a->at, "mov: memory to memory is not an instruction");
}

/* name, prefix, opcode: for the scalar SSE instructions, xmm, xmm/mem */
typedef struct {
    const char *name;
    int         pfx;
    uint32_t    op;
} Sse;

static const Sse sse_ops[] = {
    { "addsd", 0xF2, 0x0F58 }, { "subsd", 0xF2, 0x0F5C }, { "mulsd", 0xF2, 0x0F59 }, { "divsd", 0xF2, 0x0F5E },
    { "sqrtsd", 0xF2, 0x0F51 }, { "minsd", 0xF2, 0x0F5D }, { "maxsd", 0xF2, 0x0F5F }, { "addss", 0xF3, 0x0F58 },
    { "subss", 0xF3, 0x0F5C }, { "mulss", 0xF3, 0x0F59 }, { "divss", 0xF3, 0x0F5E }, { "sqrtss", 0xF3, 0x0F51 },
    { "minss", 0xF3, 0x0F5D }, { "maxss", 0xF3, 0x0F5F }, { "cvtsd2ss", 0xF2, 0x0F5A }, { "cvtss2sd", 0xF3, 0x0F5A },
    { "ucomisd", 0x66, 0x0F2E }, { "comisd", 0x66, 0x0F2F }, { "ucomiss", 0, 0x0F2E },  { "comiss", 0, 0x0F2F },
    { "xorpd", 0x66, 0x0F57 }, { "xorps", 0, 0x0F57 },     { "andpd", 0x66, 0x0F54 }, { "andps", 0, 0x0F54 },
    { "orpd", 0x66, 0x0F56 },  { "movaps", 0, 0x0F28 },    { "movapd", 0x66, 0x0F28 }, { "pxor", 0x66, 0x0FEF },
    { "unpcklpd", 0x66, 0x0F14 },
};

static void instruction(const char *mn, Op *ops, int n, int rep)
{
    const char *at = ops[0].at != NULL ? ops[0].at : p;
    char        lowered[24];
    snprintf(lowered, sizeof(lowered), "%s", mn);
    for (char *c = lowered; *c; c++) {
        *c = (char)lower((unsigned char)*c);
    }
    mn = lowered;
    if (rep) {
        out(rep);
    }
    static const char *const alus[] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
    for (int i = 0; i < 8; i++) {
        if (strcmp(mn, alus[i]) == 0) {
            need(2, n, mn, at);
            alu(i, &ops[0], &ops[1], mn);
            return;
        }
    }
    if (strcmp(mn, "mov") == 0) {
        need(2, n, mn, at);
        mov(&ops[0], &ops[1]);
        return;
    }
    if (strcmp(mn, "lea") == 0) {
        need(2, n, mn, at);
        if (ops[0].kind != O_REG || ops[1].kind != O_MEM) {
            as_error(at, "lea: a register and an address");
            return;
        }
        emit_rm(pfx_for(ops[0].size), ops[0].size == 8, 0x8D, 1, ops[0].reg, 0, &ops[1], 0);
        return;
    }
    if (strcmp(mn, "movzx") == 0 || strcmp(mn, "movsx") == 0) {
        need(2, n, mn, at);
        const int from = ops[1].kind == O_REG ? ops[1].size : ops[1].size;
        if (ops[0].kind != O_REG || (from != 1 && from != 2)) {
            as_error(at, "%s: a register, and a byte or a word (say which, for memory)", mn);
            return;
        }
        const uint32_t op = (mn[4] == 'z' ? 0x0FB6 : 0x0FBE) + (from == 2 ? 1 : 0);
        emit_rm(pfx_for(ops[0].size), ops[0].size == 8, op, 2, ops[0].reg, ops[1].rex8, &ops[1], 0);
        return;
    }
    if (strcmp(mn, "movsxd") == 0) {
        need(2, n, mn, at);
        emit_rm(0, 1, 0x63, 1, ops[0].reg, 0, &ops[1], 0);
        return;
    }
    if (strcmp(mn, "test") == 0) {
        need(2, n, mn, at);
        const int s = op_size(&ops[0], &ops[1], mn);
        if (ops[1].kind == O_IMM) {
            emit_rm(pfx_for(s), s == 8, s == 1 ? 0xF6 : 0xF7, 1, 0, 0, &ops[0], s == 1 ? 1 : s == 2 ? 2 : 4);
            out_value(&ops[1].v, s == 1 ? 1 : s == 2 ? 2 : 4, 0, 0);
        } else {
            Op *r = ops[1].kind == O_REG ? &ops[1] : &ops[0];
            Op *m = ops[1].kind == O_REG ? &ops[0] : &ops[1];
            emit_rm(pfx_for(s), s == 8, s == 1 ? 0x84 : 0x85, 1, r->reg, r->rex8, m, 0);
        }
        return;
    }
    if (strcmp(mn, "xchg") == 0) {
        need(2, n, mn, at);
        const int s = op_size(&ops[0], &ops[1], mn);
        Op       *r = ops[1].kind == O_REG ? &ops[1] : &ops[0];
        Op       *m = ops[1].kind == O_REG ? &ops[0] : &ops[1];
        emit_rm(pfx_for(s), s == 8, s == 1 ? 0x86 : 0x87, 1, r->reg, r->rex8, m, 0);
        return;
    }
    static const char *const unary[] = { "", "", "not", "neg", "mul", "imul", "div", "idiv" };
    for (int i = 2; i < 8; i++) {
        if (strcmp(mn, unary[i]) == 0 && (n == 1 || i != 5)) {
            need(1, n, mn, at);
            const int s = op_size(&ops[0], NULL, mn);
            emit_rm(pfx_for(s), s == 8, s == 1 ? 0xF6 : 0xF7, 1, i, 0, &ops[0], 0);
            return;
        }
    }
    if (strcmp(mn, "imul") == 0) {
        if (n == 2 && ops[1].kind != O_IMM) {
            emit_rm(pfx_for(ops[0].size), ops[0].size == 8, 0x0FAF, 2, ops[0].reg, 0, &ops[1], 0);
            return;
        }
        Op *src = n == 3 ? &ops[1] : &ops[0];
        Op *imm = n == 3 ? &ops[2] : &ops[1];
        if (ops[0].kind != O_REG || imm->kind != O_IMM) {
            as_error(at, "imul: reg, r/m or reg, r/m, imm");
            return;
        }
        if (choose(fits8(&imm->v))) {
            emit_rm(pfx_for(ops[0].size), ops[0].size == 8, 0x6B, 1, ops[0].reg, 0, src, 1);
            out_value(&imm->v, 1, 0, 0);
        } else {
            const int isz = ops[0].size == 2 ? 2 : 4;
            emit_rm(pfx_for(ops[0].size), ops[0].size == 8, 0x69, 1, ops[0].reg, 0, src, isz);
            out_value(&imm->v, isz, 0, 0);
        }
        return;
    }
    if (strcmp(mn, "inc") == 0 || strcmp(mn, "dec") == 0) {
        need(1, n, mn, at);
        const int s = op_size(&ops[0], NULL, mn);
        emit_rm(pfx_for(s), s == 8, s == 1 ? 0xFE : 0xFF, 1, mn[0] == 'd', 0, &ops[0], 0);
        return;
    }
    static const char *const shifts[] = { "rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar" };
    for (int i = 0; i < 8; i++) {
        if (strcmp(mn, shifts[i]) == 0) {
            const int ext = i == 6 ? 4 : i;
            const int s   = op_size(&ops[0], NULL, mn);
            if (n == 1 || (n == 2 && ops[1].kind == O_IMM && ops[1].v.sym == NULL && ops[1].v.val == 1 && !ops[1].v.unknown)) {
                emit_rm(pfx_for(s), s == 8, s == 1 ? 0xD0 : 0xD1, 1, ext, 0, &ops[0], 0);
            } else if (ops[1].kind == O_REG && ops[1].reg == 1 && ops[1].size == 1) {
                emit_rm(pfx_for(s), s == 8, s == 1 ? 0xD2 : 0xD3, 1, ext, 0, &ops[0], 0);
            } else if (ops[1].kind == O_IMM) {
                emit_rm(pfx_for(s), s == 8, s == 1 ? 0xC0 : 0xC1, 1, ext, 0, &ops[0], 1);
                out_value(&ops[1].v, 1, 0, 0);
            } else {
                as_error(at, "%s: by 1, by cl, or by a number", mn);
            }
            return;
        }
    }
    if (strcmp(mn, "push") == 0 || strcmp(mn, "pop") == 0) {
        need(1, n, mn, at);
        const int is_push = mn[1] == 'u';
        if (ops[0].kind == O_REG) {
            if (ops[0].size != 8) {
                as_error(at, "%s takes a 64-bit register", mn);
            }
            if (ops[0].reg & 8) {
                out(0x41);
            }
            out((is_push ? 0x50 : 0x58) + (ops[0].reg & 7));
        } else if (ops[0].kind == O_IMM && is_push) {
            if (choose(fits8(&ops[0].v))) {
                out(0x6A);
                out_value(&ops[0].v, 1, 0, 0);
            } else {
                out(0x68);
                out_value(&ops[0].v, 4, 0, 0);
            }
        } else if (ops[0].kind == O_MEM) {
            emit_rm(0, 0, is_push ? 0xFF : 0x8F, 1, is_push ? 6 : 0, 0, &ops[0], 0);
        } else {
            as_error(at, "%s: a register, memory or (push) a number", mn);
        }
        return;
    }
    if (strcmp(mn, "call") == 0 || strcmp(mn, "jmp") == 0) {
        need(1, n, mn, at);
        const int is_call = mn[0] == 'c';
        if (ops[0].kind == O_IMM) {
            out(is_call ? 0xE8 : 0xE9);
            out_value(&ops[0].v, 4, 1, 0);
        } else {
            emit_rm(0, 0, 0xFF, 1, is_call ? 2 : 4, 0, &ops[0], 0);
        }
        return;
    }
    if (mn[0] == 'j' && cond_code(mn + 1) >= 0) {
        need(1, n, mn, at);
        out(0x0F);
        out(0x80 + cond_code(mn + 1));
        out_value(&ops[0].v, 4, 1, 0);
        return;
    }
    if (strncmp(mn, "set", 3) == 0 && cond_code(mn + 3) >= 0) {
        need(1, n, mn, at);
        emit_rm(0, 0, 0x0F90 + (uint32_t)cond_code(mn + 3), 2, 0, 0, &ops[0], 0);
        return;
    }
    if (strncmp(mn, "cmov", 4) == 0 && cond_code(mn + 4) >= 0) {
        need(2, n, mn, at);
        emit_rm(pfx_for(ops[0].size), ops[0].size == 8, 0x0F40 + (uint32_t)cond_code(mn + 4), 2, ops[0].reg, 0, &ops[1], 0);
        return;
    }
    if (strcmp(mn, "ret") == 0) {
        if (n == 1) {
            out(0xC2);
            out_value(&ops[0].v, 2, 0, 0);
        } else {
            out(0xC3);
        }
        return;
    }
    if (strcmp(mn, "int") == 0) {
        need(1, n, mn, at);
        if (ops[0].v.val == 3 && ops[0].v.sym == NULL) {
            out(0xCC);
            return;
        }
        out(0xCD);
        out_value(&ops[0].v, 1, 0, 0);
        return;
    }
    /* no operands */
    static const struct {
        const char *n;
        int         b[3];
        int         len;
    } plain[] = {
        { "nop", { 0x90 }, 1 },        { "ret", { 0xC3 }, 1 },        { "leave", { 0xC9 }, 1 },
        { "hlt", { 0xF4 }, 1 },        { "int3", { 0xCC }, 1 },       { "syscall", { 0x0F, 0x05 }, 2 },
        { "ud2", { 0x0F, 0x0B }, 2 },  { "cqo", { 0x48, 0x99 }, 2 },  { "cdq", { 0x99 }, 1 },
        { "cdqe", { 0x48, 0x98 }, 2 }, { "cwde", { 0x98 }, 1 },       { "cbw", { 0x66, 0x98 }, 2 },
        { "cwd", { 0x66, 0x99 }, 2 },  { "clc", { 0xF8 }, 1 },        { "stc", { 0xF9 }, 1 },
        { "cld", { 0xFC }, 1 },        { "std", { 0xFD }, 1 },        { "pause", { 0xF3, 0x90 }, 2 },
        { "movsb", { 0xA4 }, 1 },      { "movsw", { 0x66, 0xA5 }, 2 }, { "movsq", { 0x48, 0xA5 }, 2 },
        { "stosb", { 0xAA }, 1 },      { "stosw", { 0x66, 0xAB }, 2 }, { "stosd", { 0xAB }, 1 },
        { "stosq", { 0x48, 0xAB }, 2 }, { "lodsb", { 0xAC }, 1 },     { "lodsq", { 0x48, 0xAD }, 2 },
        { "scasb", { 0xAE }, 1 },      { "cmpsb", { 0xA6 }, 1 },      { "cpuid", { 0x0F, 0xA2 }, 2 },
        { "rdtsc", { 0x0F, 0x31 }, 2 },
    };
    if (n == 0) {
        for (unsigned i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
            if (strcmp(mn, plain[i].n) == 0) {
                for (int k = 0; k < plain[i].len; k++) {
                    out(plain[i].b[k]);
                }
                return;
            }
        }
        if (strcmp(mn, "movsd") == 0) {
            out(0xA5); /* the string move: without operands */
            return;
        }
    }
    /* SSE */
    if (strcmp(mn, "movsd") == 0 || strcmp(mn, "movss") == 0) {
        need(2, n, mn, at);
        const int pf = mn[4] == 'd' ? 0xF2 : 0xF3;
        if (ops[0].kind == O_XMM) {
            emit_rm(pf, 0, 0x0F10, 2, ops[0].reg, 0, &ops[1], 0);
        } else if (ops[1].kind == O_XMM) {
            emit_rm(pf, 0, 0x0F11, 2, ops[1].reg, 0, &ops[0], 0);
        } else {
            as_error(at, "%s: one side must be an xmm register", mn);
        }
        return;
    }
    if (strcmp(mn, "movq") == 0 || strcmp(mn, "movd") == 0) {
        need(2, n, mn, at);
        const int w = mn[3] == 'q';
        if (ops[0].kind == O_XMM && ops[1].kind == O_XMM) {
            emit_rm(0xF3, 0, 0x0F7E, 2, ops[0].reg, 0, &ops[1], 0); /* movq xmm, xmm */
        } else if (ops[0].kind == O_XMM) {
            emit_rm(0x66, w, 0x0F6E, 2, ops[0].reg, 0, &ops[1], 0);
        } else if (ops[1].kind == O_XMM) {
            emit_rm(0x66, w, 0x0F7E, 2, ops[1].reg, 0, &ops[0], 0);
        } else {
            as_error(at, "%s: one side must be an xmm register", mn);
        }
        return;
    }
    if (strcmp(mn, "cvtsi2sd") == 0 || strcmp(mn, "cvtsi2ss") == 0) {
        need(2, n, mn, at);
        const int w = ops[1].kind == O_REG ? ops[1].size == 8 : ops[1].size == 8;
        emit_rm(mn[7] == 'd' ? 0xF2 : 0xF3, w, 0x0F2A, 2, ops[0].reg, 0, &ops[1], 0);
        return;
    }
    if (strcmp(mn, "cvttsd2si") == 0 || strcmp(mn, "cvttss2si") == 0 || strcmp(mn, "cvtsd2si") == 0 ||
        strcmp(mn, "cvtss2si") == 0) {
        need(2, n, mn, at);
        const int tr = mn[4] == 't';
        const int pf = mn[tr ? 5 : 4] == 'd' ? 0xF2 : 0xF3;
        emit_rm(pf, ops[0].size == 8, tr ? 0x0F2C : 0x0F2D, 2, ops[0].reg, 0, &ops[1], 0);
        return;
    }
    for (unsigned i = 0; i < sizeof(sse_ops) / sizeof(sse_ops[0]); i++) {
        if (strcmp(mn, sse_ops[i].name) == 0) {
            need(2, n, mn, at);
            if (ops[0].kind != O_XMM) {
                as_error(at, "%s: an xmm register first", mn);
                return;
            }
            emit_rm(sse_ops[i].pfx, 0, sse_ops[i].op, 2, ops[0].reg, 0, &ops[1], 0);
            return;
        }
    }
    as_error(at, "'%s' is not an instruction as knows (as --help lists them)", mn);
}

/* -- data -- */

static void data(int size, const char *at)
{
    for (;;) {
        spaces();
        if (*p == '"' || *p == '\'' || *p == '`') {
            /* a string: its bytes; a short one where a number would be is a number */
            const char  q = *p++;
            const char *s = p;
            while (*p && *p != q) {
                if (*p == '\\' && q == '`' && p[1]) {
                    p++;
                }
                p++;
            }
            const char *e = p;
            if (*p == q) {
                p++;
            } else {
                as_error(s, "a string that does not end on its line");
            }
            int n = 0;
            for (const char *c = s; c < e; c++, n++) {
                int ch = (unsigned char)*c;
                if (ch == '\\' && q == '`' && c + 1 < e) {
                    c++;
                    ch = *c == 'n' ? '\n' : *c == 't' ? '\t' : *c == 'r' ? '\r' : *c == '0' ? 0 : *c == 'e' ? 27 : *c;
                }
                out(ch);
            }
            /* padded to the unit */
            while (n % size != 0) {
                out(0);
                n++;
            }
        } else {
            Val v = expr(0);
            out_value(&v, size, 0, 0);
        }
        spaces();
        if (*p != ',') {
            break;
        }
        p++;
    }
    (void)at;
}

/* -- a line -- */

static int sec_of(const char *s)
{
    if (strcmp(s, ".text") == 0 || strcmp(s, "text") == 0) {
        return SEC_TEXT;
    }
    if (strcmp(s, ".data") == 0 || strcmp(s, "data") == 0) {
        return SEC_DATA;
    }
    if (strcmp(s, ".rodata") == 0 || strcmp(s, "rodata") == 0 || strcmp(s, ".rdata") == 0) {
        return SEC_RODATA;
    }
    if (strcmp(s, ".bss") == 0 || strcmp(s, "bss") == 0) {
        return SEC_BSS;
    }
    return -1;
}

static void define_label(const char *name, const char *at)
{
    Label *l = label(name, 1);
    if (pass == 1 && l->defined) {
        as_error(at, "'%s' is defined twice", name);
    }
    l->section = cur_sec;
    l->offset  = here_off();
    l->defined = 1;
    if (pass == 2 && !l->global) {
        add_sym(obj, format(".A.%s", name), cur_sec, here_off(), 0, 1, 1);
    } else if (pass == 2) {
        add_sym(obj, name, cur_sec, here_off(), 0, 0, 1);
    }
}

static void do_line(char *line)
{
    p           = line;
    stmt_start  = here_off();
    choice_slot = 0;
    spaces();
    /* a label, or several */
    for (;;) {
        const char *s = p;
        while (is_word_char(*p)) {
            p++;
        }
        const int n = (int)(p - s);
        spaces();
        if (n > 0 && *p == ':') {
            p++;
            char *name = full_name(s, n);
            if (s[0] != '.') {
                snprintf(last_global, sizeof(last_global), "%.*s", n, s);
            }
            define_label(name, s);
            spaces();
            stmt_start = here_off();
            continue;
        }
        p = s;
        break;
    }
    if (*p == '\0' || *p == ';') {
        return;
    }
    const char *word = p;
    while (is_word_char(*p)) {
        p++;
    }
    char mn[32];
    snprintf(mn, sizeof(mn), "%.*s", (int)(p - word), word);
    for (char *c = mn; *c; c++) {
        *c = (char)lower((unsigned char)*c);
    }
    spaces();
    /* NAME equ value */
    if (ci_ncmp(p, "equ", 3) == 0 && !is_word_char(p[3])) {
        p += 3;
        char  *name = full_name(word, (int)strlen(mn));
        Label *l    = label(name, 1);
        Val    v    = expr(0);
        if (v.sym != NULL) {
            as_error(word, "equ needs a number (a difference of labels in one section is one)");
        }
        l->section = 0;
        l->offset  = v.val;
        l->defined = !v.unknown;
        l->pure    = !v.impure;
        return;
    }
    if (strcmp(mn, "section") == 0 || strcmp(mn, "segment") == 0) {
        const char *s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ';') {
            p++;
        }
        char name[32];
        snprintf(name, sizeof(name), "%.*s", (int)(p - s), s);
        const int sec = sec_of(name);
        if (sec < 0) {
            as_error(s, "a section as does not have: .text, .data, .rodata or .bss");
            return;
        }
        cur_sec = sec;
        return;
    }
    if (strcmp(mn, ".text") == 0 || strcmp(mn, ".data") == 0 || strcmp(mn, ".bss") == 0 || strcmp(mn, ".rodata") == 0) {
        cur_sec = sec_of(mn);
        return;
    }
    if (strcmp(mn, "global") == 0 || strcmp(mn, "extern") == 0 || strcmp(mn, ".globl") == 0 || strcmp(mn, ".global") == 0) {
        for (;;) {
            spaces();
            const char *s = p;
            while (is_word_char(*p)) {
                p++;
            }
            if (p == s) {
                break;
            }
            Label *l = label(xstrndup(s, (int)(p - s)), 1);
            if (mn[0] == 'e') {
                if (!l->defined) {
                    l->section = -1;
                }
            } else {
                l->global = 1;
            }
            spaces();
            if (*p != ',') {
                break;
            }
            p++;
        }
        return;
    }
    if (strcmp(mn, "bits") == 0 || strcmp(mn, "default") == 0 || strcmp(mn, "cpu") == 0) {
        return; /* 64 bits, rip-relative: what there is */
    }
    if (strcmp(mn, "align") == 0) {
        Val       v = expr(0);
        const int a = (int)v.val;
        if (a <= 0 || (a & (a - 1)) != 0) {
            as_error(word, "align needs a power of two");
            return;
        }
        while (here_off() % a != 0) {
            out(cur_sec == SEC_TEXT ? 0x90 : 0);
        }
        return;
    }
    if (strcmp(mn, "times") == 0) {
        Val v = expr(0);
        if (v.sym != NULL || v.unknown) {
            as_error(word, "times needs a number known by then");
            return;
        }
        char *rest = (char *)p;
        for (long i = 0; i < v.val; i++) {
            do_line(rest);
        }
        return;
    }
    static const struct {
        const char *n;
        int         size, res;
    } dd[] = { { "db", 1, 0 }, { "dw", 2, 0 }, { "dd", 4, 0 }, { "dq", 8, 0 }, { "resb", 1, 1 }, { "resw", 2, 1 },
               { "resd", 4, 1 }, { "resq", 8, 1 }, { ".byte", 1, 0 }, { ".word", 2, 0 }, { ".long", 4, 0 },
               { ".quad", 8, 0 } };
    for (unsigned i = 0; i < sizeof(dd) / sizeof(dd[0]); i++) {
        if (strcmp(mn, dd[i].n) == 0) {
            if (dd[i].res) {
                Val v = expr(0);
                for (long k = 0; k < v.val * dd[i].size; k++) {
                    out(0);
                }
                return;
            }
            data(dd[i].size, word);
            return;
        }
    }
    int rep = 0;
    if (strcmp(mn, "rep") == 0 || strcmp(mn, "repe") == 0 || strcmp(mn, "repz") == 0 || strcmp(mn, "repne") == 0 ||
        strcmp(mn, "repnz") == 0 || strcmp(mn, "lock") == 0) {
        rep = mn[0] == 'l' ? 0xF0 : (strcmp(mn, "repne") == 0 || strcmp(mn, "repnz") == 0) ? 0xF2 : 0xF3;
        word = p;
        while (is_word_char(*p)) {
            p++;
        }
        snprintf(mn, sizeof(mn), "%.*s", (int)(p - word), word);
        spaces();
    }
    if (cur_sec != SEC_TEXT && pass == 1) {
        as_error(word, "an instruction outside .text");
    }
    Op ops[3];
    int n = 0;
    memset(ops, 0, sizeof(ops));
    spaces();
    while (*p && *p != ';' && n < 3) {
        ops[n++] = operand();
        spaces();
        if (*p == ',') {
            p++;
            continue;
        }
        break;
    }
    spaces();
    if (*p && *p != ';') {
        as_error(p, "more after the instruction than it takes");
    }
    instruction(mn, ops, n, rep);
}

static void assemble_pass(void)
{
    for (int i = 0; i < 5; i++) {
        buf_free(&secs[i]);
    }
    bss_size       = 0;
    cur_sec        = SEC_TEXT;
    last_global[0] = '\0';
    stmt_index     = 0;
    line_no        = 0;
    for (char *s = src_text; *s;) {
        char *e = s;
        while (*e && *e != '\n') {
            e++;
        }
        line_no++;
        line_start = s;
        char *line = xstrndup(s, (int)(e - s));
        line_copy  = line;
        /* the comment off: a ; outside quotes */
        char q = 0;
        for (char *c = line; *c; c++) {
            if (q) {
                if (*c == q) {
                    q = 0;
                }
            } else if (*c == '"' || *c == '\'' || *c == '`') {
                q = *c;
            } else if (*c == ';') {
                *c = '\0';
                break;
            }
        }
        const int  sec0 = cur_sec;
        const long off0 = here_off();
        do_line(line);
        if (listing && pass == 2) {
            /* where, the bytes, the line */
            const long  off1 = here_off();
            const char *bytes = sec0 == SEC_BSS || cur_sec != sec0 ? NULL : secs[sec0].p + off0;
            printf("%5d %c %06lx  ", line_no, sec0 == SEC_TEXT ? 't' : sec0 == SEC_DATA ? 'd' : sec0 == SEC_RODATA ? 'r' : 'b',
                   off0);
            char hex[32];
            int  h = 0;
            for (long k = off0; bytes != NULL && k < off1 && k - off0 < 10; k++) {
                h += snprintf(hex + h, sizeof(hex) - (size_t)h, "%02x", (unsigned char)bytes[k - off0]);
            }
            if (off1 - off0 > 10) {
                hex[h++] = '+', hex[h] = '\0';
            }
            hex[h] = '\0';
            printf("%-21s  %.*s\n", hex, (int)(e - s), s);
        }
        stmt_index++;
        s = *e ? e + 1 : e;
    }
}

int main(int argc, char **argv)
{
    const char *in = NULL, *outp = NULL;
    int         only_obj = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            outp = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0) {
            only_obj = 1;
        } else if (strcmp(argv[i], "-l") == 0) {
            listing = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("usage: as [-c] [-l] [-o out] file.asm\n"
                   "x86-64, Intel syntax: NASM's directives (section, global, extern, equ, db dw dd dq, resb..., times, align)\n"
                   "and mov movzx movsx movsxd lea add sub adc sbb and or xor cmp test inc dec neg not mul imul div idiv\n"
                   "shl sal shr sar rol ror push pop call ret jmp jcc setcc cmovcc xchg cqo cdq cdqe cwde leave nop int\n"
                   "syscall hlt ud2 movs stos lods (rep), and movsd movss movq movd addsd subsd mulsd divsd sqrtsd\n"
                   "minsd maxsd cvtsi2sd cvttsd2si cvtsd2ss cvtss2sd ucomisd comisd xorpd xorps andpd movaps pxor (and ss)\n");
            return 0;
        } else if (argv[i][0] == '-') {
            printf("as: %s: an option this does not have\n", argv[i]);
            return 2;
        } else {
            in = argv[i];
        }
    }
    if (in == NULL) {
        printf("usage: as [-c] [-l] [-o out] file.asm\n");
        return 2;
    }
    colour = isatty(1);
    long len;
    src_text = read_file(in, &len);
    if (src_text == NULL) {
        printf("as: %s: no such file\n", in);
        return 1;
    }
    src_name = in;
    obj      = new_object(in);
    pass     = 1;
    assemble_pass();
    if (as_errors > 0) {
        return 1;
    }
    pass = 2;
    assemble_pass();
    if (as_errors > 0) {
        return 1;
    }
    /* the sections into the object */
    buf_add(&obj->text, secs[SEC_TEXT].p, secs[SEC_TEXT].n);
    buf_add(&obj->rodata, secs[SEC_RODATA].p, secs[SEC_RODATA].n);
    buf_add(&obj->data, secs[SEC_DATA].p, secs[SEC_DATA].n);
    obj->bss_size = bss_size;
    /* the symbols' sizes: to the next symbol in the section, so the REPL-free linker can place them */
    for (int i = 0; i < obj->nsyms; i++) {
        Sym *s     = &obj->syms[i];
        long next  = s->section == SEC_BSS ? bss_size : s->section == SEC_TEXT ? obj->text.n : s->section == SEC_DATA ? obj->data.n : obj->rodata.n;
        for (int k = 0; k < obj->nsyms; k++) {
            if (obj->syms[k].section == s->section && obj->syms[k].offset > s->offset && obj->syms[k].offset < next) {
                next = obj->syms[k].offset;
            }
        }
        s->size = next - s->offset;
    }
    if (only_obj) {
        char *name = outp != NULL ? (char *)outp : NULL;
        if (name == NULL) {
            const char *base = strrchr(in, '/');
            base             = base != NULL ? base + 1 : in;
            const char *dot  = strrchr(base, '.');
            name             = format("%.*s.o", dot != NULL ? (int)(dot - base) : (int)strlen(base), base);
        }
        if (!write_object(obj, name)) {
            printf("as: %s cannot be written\n", name);
            return 1;
        }
        return 0;
    }
    Label *start = label("_start", 0);
    if (start == NULL || !start->defined) {
        printf("as: no _start: a program begins there (for a function C calls, as -c and link it with cc)\n");
        return 1;
    }
    if (!start->global) {
        /* the linker finds the entry by its name */
        add_sym(obj, "_start", start->section, start->offset, 0, 0, 1);
    }
    char *name = outp != NULL ? (char *)outp : NULL;
    if (name == NULL) {
        const char *base = strrchr(in, '/');
        base             = base != NULL ? base + 1 : in;
        const char *dot  = strrchr(base, '.');
        name             = dot != NULL ? format("%.*s", (int)(dot - base), base) : format("a.out");
    }
    long code, dat;
    if (link_program(&obj, 1, name, &code, &dat) <= 0) {
        return 1;
    }
    return 0;
}
