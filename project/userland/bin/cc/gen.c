/* gen.c: the tree into x86-64 machine code.
 *
 * There is no assembler between: each instruction's bytes are made here,
 * by a small encoder of ModRM, SIB and REX. The code is a stack machine's
 * with registers for the top: an integer or a pointer is worked out into
 * rax, a float or a double into xmm0, a struct's or an array's address
 * into rax; a binary operator's left side waits on the stack while the
 * right is worked out - unless the right is a constant or a variable,
 * which are fetched straight into rcx or xmm1. Conditions jump on the
 * flags of their comparison, without making a 0 or 1 first.
 *
 * A value in rax is always whole: sign- or zero-extended from its type's
 * width to 64 bits, so comparisons and conversions can use all of it.
 *
 * Calls are cc's own convention (cc.h): arguments pushed right to left, a
 * slot of 8 bytes each, a struct in as many as it needs; a returned
 * struct through a pointer pushed last. The parameters are then at
 * rbp + 16 and up, the locals below rbp. */

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
#define RIP (-1) /* a base register meaning rip + a label's displacement */

static Buf *text;
static int  depth;      /* the pushes outstanding: 0 between statements */
static Obj *gen_fn;     /* the function being made */
static int  return_label;

static void byte(int b)
{
    char c = (char)b;
    buf_add(text, &c, 1);
}

static void e32(uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    buf_add(text, b, 4);
}

static void e64(uint64_t v)
{
    e32((uint32_t)v);
    e32((uint32_t)(v >> 32));
}

static void patch32(int at, uint32_t v)
{
    uint8_t *p = (uint8_t *)text->p + at;
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

static int here(void)
{
    return text->n;
}

/* -- the encoder -- */

static const char *rip_label; /* for the next RIP-based operand: the label it is relative to */
static long        rip_addend;
static int         force_rex; /* a REX even with no bits: for sil and dil as bytes */
static int         new_glabel(void);
static void        jcc(int cc, int label);
static void        jmp(int label);
static void        place(int label);

static void opcode(uint32_t op, int len)
{
    for (int i = len - 1; i >= 0; i--) {
        byte((int)(op >> (8 * i)) & 0xFF);
    }
}

/* reg, [base + disp] (or rip + label). pfx: 0x66, 0xF2 or 0xF3 before REX; w: REX.W. */
static void op_mem(int pfx, int w, uint32_t op, int oplen, int reg, int base, long disp)
{
    if (pfx) {
        byte(pfx);
    }
    const int rex = 0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | (base != RIP && (base & 8) ? 1 : 0);
    if (rex != 0x40 || force_rex) {
        byte(rex);
    }
    opcode(op, oplen);
    const int r = reg & 7;
    if (base == RIP) {
        byte(0x05 | r << 3);
        add_rel(cur_obj, SEC_TEXT, here(), rip_label, rip_addend - 4, R_REL32);
        e32(0);
        return;
    }
    const int b = base & 7;
    if (disp == 0 && b != 5) {
        byte(r << 3 | b);
        if (b == 4) {
            byte(0x24);
        }
    } else if (disp >= -128 && disp <= 127) {
        byte(0x40 | r << 3 | b);
        if (b == 4) {
            byte(0x24);
        }
        byte((int)disp);
    } else {
        byte(0x80 | r << 3 | b);
        if (b == 4) {
            byte(0x24);
        }
        e32((uint32_t)disp);
    }
}

/* reg, rm - both registers. */
static void op_reg(int pfx, int w, uint32_t op, int oplen, int reg, int rm)
{
    if (pfx) {
        byte(pfx);
    }
    const int rex = 0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((rm & 8) ? 1 : 0);
    if (rex != 0x40) {
        byte(rex);
    }
    opcode(op, oplen);
    byte(0xC0 | (reg & 7) << 3 | (rm & 7));
}

static void mov_rr(int dst, int src)
{
    if (dst != src) {
        op_reg(0, 1, 0x89, 1, src, dst);
    }
}

static void mov_imm(int reg, long v)
{
    if (v == 0) {
        op_reg(0, 0, 0x31, 1, reg, reg); /* xor r32, r32 */
    } else if (v > 0 && v <= 0xFFFFFFFFL) {
        if (reg & 8) {
            byte(0x41);
        }
        byte(0xB8 + (reg & 7)); /* mov r32, imm32: zero-extended */
        e32((uint32_t)v);
    } else if (v == (int)v) {
        op_reg(0, 1, 0xC7, 1, 0, reg); /* mov r64, simm32 */
        e32((uint32_t)v);
    } else {
        byte(0x48 | ((reg & 8) ? 1 : 0));
        byte(0xB8 + (reg & 7));
        e64((uint64_t)v);
    }
}

static void lea(int reg, int base, long disp)
{
    op_mem(0, 1, 0x8D, 1, reg, base, disp);
}

/* reg = *(type *)[base + disp], whole to 64 bits. */
static void load_mem(int reg, int base, long disp, Type *ty)
{
    if (ty->kind == TY_BOOL) {
        op_mem(0, 0, 0x0FB6, 2, reg, base, disp);
        return;
    }
    switch (ty->size) {
    case 1: op_mem(0, 1, ty->unsig ? 0x0FB6 : 0x0FBE, 2, reg, base, disp); return;
    case 2: op_mem(0, 1, ty->unsig ? 0x0FB7 : 0x0FBF, 2, reg, base, disp); return;
    case 4:
        if (ty->unsig) {
            op_mem(0, 0, 0x8B, 1, reg, base, disp); /* mov r32 zero-extends */
        } else {
            op_mem(0, 1, 0x63, 1, reg, base, disp); /* movsxd */
        }
        return;
    default: op_mem(0, 1, 0x8B, 1, reg, base, disp); return;
    }
}

/* *(size *)[base + disp] = reg. */
static void store_mem(int reg, int base, long disp, int size)
{
    switch (size) {
    case 1:
        force_rex = reg >= 4 && reg < 8; /* without a REX those would be ah, ch, dh, bh */
        op_mem(0, 0, 0x88, 1, reg, base, disp);
        force_rex = 0;
        return;
    case 2: op_mem(0x66, 0, 0x89, 1, reg, base, disp); return;
    case 4: op_mem(0, 0, 0x89, 1, reg, base, disp); return;
    default: op_mem(0, 1, 0x89, 1, reg, base, disp); return;
    }
}

static void loadf_mem(int xreg, int base, long disp, Type *ty)
{
    op_mem(ty->kind == TY_FLOAT ? 0xF3 : 0xF2, 0, 0x0F10, 2, xreg, base, disp); /* movss / movsd */
}

static void storef_mem(int xreg, int base, long disp, Type *ty)
{
    op_mem(ty->kind == TY_FLOAT ? 0xF3 : 0xF2, 0, 0x0F11, 2, xreg, base, disp);
}

static void push(void)
{
    byte(0x50);
    depth++;
}

static void pop(int reg)
{
    if (reg & 8) {
        byte(0x41);
    }
    byte(0x58 + (reg & 7));
    depth--;
}

static void sub_rsp(int n)
{
    op_reg(0, 1, 0x81, 1, 5, RSP);
    e32((uint32_t)n);
}

static void add_rsp(int n)
{
    if (n == 0) {
        return;
    }
    op_reg(0, 1, 0x81, 1, 0, RSP);
    e32((uint32_t)n);
}

static void pushf(void)
{
    sub_rsp(8);
    op_mem(0xF2, 0, 0x0F11, 2, 0, RSP, 0); /* movsd [rsp], xmm0 */
    depth++;
}

static void popf(int xreg)
{
    op_mem(0xF2, 0, 0x0F10, 2, xreg, RSP, 0); /* movsd xmm, [rsp] */
    add_rsp(8);
    depth--;
}

/* op rax, imm32 for the /n group 0x81: 0 add, 1 or, 4 and, 5 sub, 6 xor, 7 cmp. */
static void alu_imm(int ext, int reg, long v)
{
    if (v >= -128 && v <= 127) {
        op_reg(0, 1, 0x83, 1, ext, reg);
        byte((int)v);
    } else {
        op_reg(0, 1, 0x81, 1, ext, reg);
        e32((uint32_t)v);
    }
}

/* -- labels within a function -- */

static int *label_at;
static int  label_cap;

typedef struct Jump {
    struct Jump *next;
    int          at, label;
} Jump;

static Jump *jumps;

static void place(int label)
{
    if (label >= label_cap) {
        int cap = label_cap ? label_cap : 1024;
        while (cap <= label) {
            cap *= 2;
        }
        int *g = malloc(sizeof(int) * (size_t)cap);
        for (int i = 0; i < cap; i++) {
            g[i] = i < label_cap ? label_at[i] : -1;
        }
        free(label_at);
        label_at  = g;
        label_cap = cap;
    }
    label_at[label] = here();
}

static void jump_to(int label)
{
    Jump *j  = xalloc(sizeof(Jump));
    j->at    = here();
    j->label = label;
    j->next  = jumps;
    jumps    = j;
    e32(0);
}

static void jmp(int label)
{
    byte(0xE9);
    jump_to(label);
}

/* jcc by its condition code: 4 e, 5 ne, 2 b, 3 ae, 6 be, 7 a, 0xC l, 0xD ge, 0xE le, 0xF g, 0xA p, 0xB np */
static void jcc(int cc, int label)
{
    byte(0x0F);
    byte(0x80 | cc);
    jump_to(label);
}

static void setcc(int cc)
{
    byte(0x0F);
    byte(0x90 | cc);
    byte(0xC0); /* al */
    op_reg(0, 0, 0x0FB6, 2, RAX, RAX); /* movzx eax, al */
}

/* -- values -- */

static void gen_expr(Node *n);
static void gen_addr(Node *n);
static void gen_stmt(Node *n);

/* rax made the type's: cut to its width, and extended back by its sign. */
static void cast_int(Type *ty)
{
    if (ty->kind == TY_BOOL) {
        op_reg(0, 1, 0x85, 1, RAX, RAX); /* test rax, rax */
        setcc(5);
        return;
    }
    switch (ty->size) {
    case 1: op_reg(0, 1, ty->unsig ? 0x0FB6 : 0x0FBE, 2, RAX, RAX); return;
    case 2: op_reg(0, 1, ty->unsig ? 0x0FB7 : 0x0FBF, 2, RAX, RAX); return;
    case 4:
        if (ty->unsig) {
            op_reg(0, 0, 0x89, 1, RAX, RAX); /* mov eax, eax */
        } else {
            op_reg(0, 1, 0x63, 1, RAX, RAX); /* movsxd rax, eax */
        }
        return;
    default: return;
    }
}

static int is_float_t(Type *t)
{
    return t->kind == TY_FLOAT;
}

/* rax (or xmm0) of type from, into type to. */
static void gen_cast(Type *from, Type *to)
{
    if (to->kind == TY_VOID) {
        return;
    }
    if (from->kind == TY_ARRAY || from->kind == TY_FUNC) {
        from = pointer_to(ty_void); /* its address */
    }
    if (from->kind == TY_STRUCT || to->kind == TY_STRUCT || to->kind == TY_ARRAY) {
        return;
    }
    const int ff = is_flonum(from), tf = is_flonum(to);
    if (to->kind == TY_BOOL) {
        if (ff) {
            op_reg(0, 0, 0x0F57, 2, 1, 1); /* xorps xmm1, xmm1 */
            op_reg(is_float_t(from) ? 0 : 0x66, 0, 0x0F2E, 2, 0, 1); /* ucomis xmm0, xmm1 */
            byte(0x0F), byte(0x95), byte(0xC0); /* setne al */
            byte(0x0F), byte(0x9A), byte(0xC1); /* setp cl */
            byte(0x08), byte(0xC8);             /* or al, cl */
            op_reg(0, 0, 0x0FB6, 2, RAX, RAX);
            return;
        }
        op_reg(0, 1, 0x85, 1, RAX, RAX);
        setcc(5);
        return;
    }
    if (!ff && !tf) {
        cast_int(to);
        return;
    }
    if (ff && tf) {
        if (from->kind == TY_FLOAT && to->kind == TY_DOUBLE) {
            op_reg(0xF3, 0, 0x0F5A, 2, 0, 0); /* cvtss2sd */
        } else if (from->kind == TY_DOUBLE && to->kind == TY_FLOAT) {
            op_reg(0xF2, 0, 0x0F5A, 2, 0, 0); /* cvtsd2ss */
        }
        return;
    }
    const int pf = to->kind == TY_FLOAT || from->kind == TY_FLOAT ? 0xF3 : 0xF2;
    if (tf) {
        /* an integer, whole in rax, to floating */
        if (from->unsig && from->size == 8) {
            /* rax as unsigned: halved (keeping the low bit) past 2^63, converted, doubled */
            const int big = new_glabel(), end = new_glabel();
            op_reg(0, 1, 0x85, 1, RAX, RAX);    /* test rax, rax */
            jcc(8, big);                        /* js */
            op_reg(pf, 1, 0x0F2A, 2, 0, RAX);   /* cvtsi2s? xmm0, rax */
            jmp(end);
            place(big);
            mov_rr(RCX, RAX);
            byte(0x48), byte(0xD1), byte(0xE9); /* shr rcx, 1 */
            byte(0x83), byte(0xE0), byte(0x01); /* and eax, 1 */
            byte(0x48), byte(0x09), byte(0xC1); /* or rcx, rax */
            op_reg(pf, 1, 0x0F2A, 2, 0, RCX);   /* cvtsi2s? xmm0, rcx */
            op_reg(pf, 0, 0x0F58, 2, 0, 0);     /* adds? xmm0, xmm0 */
            place(end);
            return;
        }
        op_reg(pf, 1, 0x0F2A, 2, 0, RAX);
        return;
    }
    /* floating to an integer: truncated toward zero */
    if (to->unsig && to->size == 8) {
        /* past 2^63: 2^63 taken off first, and its bit put back */
        const uint64_t two63 = from->kind == TY_FLOAT ? 0x5F000000ULL : 0x43E0000000000000ULL;
        mov_imm(RAX, (long)two63);
        if (from->kind == TY_FLOAT) {
            op_reg(0x66, 0, 0x0F6E, 2, 1, RAX); /* movd xmm1, eax */
        } else {
            op_reg(0x66, 1, 0x0F6E, 2, 1, RAX); /* movq xmm1, rax */
        }
        const int big = new_glabel(), end = new_glabel();
        op_reg(from->kind == TY_FLOAT ? 0 : 0x66, 0, 0x0F2E, 2, 0, 1); /* ucomis xmm0, xmm1 */
        jcc(3, big);                                                  /* jae */
        op_reg(pf, 1, 0x0F2C, 2, RAX, 0);                             /* cvtts?2si rax, xmm0 */
        jmp(end);
        place(big);
        op_reg(pf, 0, 0x0F5C, 2, 0, 1);                               /* subs? xmm0, xmm1 */
        op_reg(pf, 1, 0x0F2C, 2, RAX, 0);                             /* cvtts?2si rax, xmm0 */
        mov_imm(RCX, (long)(1ULL << 63));
        op_reg(0, 1, 0x31, 1, RCX, RAX);                              /* xor rax, rcx */
        place(end);
        return;
    }
    op_reg(pf, 1, 0x0F2C, 2, RAX, 0); /* cvtts?2si rax, xmm0 */
    cast_int(to);
}

/* rax = *(type *)rax; an array, a struct or a function is its address. */
static void load(Type *ty)
{
    if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_FUNC) {
        return;
    }
    if (is_flonum(ty)) {
        loadf_mem(0, RAX, 0, ty);
        return;
    }
    load_mem(RAX, RAX, 0, ty);
}

static void copy_bytes(int dst_reg_is_rdi, int size)
{
    /* rsi = rax (the source), rdi the destination, rcx = size, rep movsb */
    (void)dst_reg_is_rdi;
    mov_rr(RSI, RAX);
    mov_imm(RCX, size);
    byte(0xF3), byte(0xA4);
}

/* *(type *)rdi = rax (or xmm0); a struct is copied from where rax points. rax is the value after. */
static void store(Type *ty)
{
    if (ty->kind == TY_STRUCT) {
        byte(0x57); /* push rdi */
        copy_bytes(1, ty->size);
        byte(0x58); /* pop rax: the destination, as the value */
        return;
    }
    if (is_flonum(ty)) {
        storef_mem(0, RDI, 0, ty);
        return;
    }
    store_mem(RAX, RDI, 0, ty->kind == TY_BOOL ? 1 : ty->size);
}

/* A bit-field's unit at rdi, its new value in rax: put in place; rax the
 * value as the field holds it. */
static void store_bitfield(Member *m)
{
    const long mask = m->bit_width >= 64 ? -1L : (1L << m->bit_width) - 1;
    mov_rr(R8, RAX);
    mov_imm(R9, mask);
    op_reg(0, 1, 0x21, 1, R9, RAX); /* and rax, r9 */
    if (m->bit_offset > 0) {
        op_reg(0, 1, 0xC1, 1, 4, RAX); /* shl rax, n */
        byte(m->bit_offset);
    }
    mov_imm(R10, ~(mask << m->bit_offset));
    Type *unit = m->ty->size == 1 ? ty_uchar : m->ty->size == 2 ? ty_ushort : m->ty->size == 4 ? ty_uint : ty_ulong;
    load_mem(R11, RDI, 0, unit);
    op_reg(0, 1, 0x21, 1, R10, R11); /* and r11, r10 */
    op_reg(0, 1, 0x09, 1, RAX, R11); /* or r11, rax */
    store_mem(R11, RDI, 0, m->ty->size);
    mov_rr(RAX, R8);
    op_reg(0, 1, 0xC1, 1, 4, RAX);
    byte(64 - m->bit_width);
    op_reg(0, 1, 0xC1, 1, m->ty->unsig ? 5 : 7, RAX); /* shr / sar */
    byte(64 - m->bit_width);
}

static void load_bitfield(Member *m)
{
    Type *unit = m->ty->size == 1 ? ty_uchar : m->ty->size == 2 ? ty_ushort : m->ty->size == 4 ? ty_uint : ty_ulong;
    load_mem(RAX, RAX, 0, unit);
    op_reg(0, 1, 0xC1, 1, 4, RAX); /* shl rax, 64 - offset - width */
    byte(64 - m->bit_offset - m->bit_width);
    op_reg(0, 1, 0xC1, 1, m->ty->unsig ? 5 : 7, RAX);
    byte(64 - m->bit_width);
}

/* Where a variable is: a local's rbp-relative place, or a global's label. */
static int var_base(Obj *v, long *disp)
{
    if (v->is_local) {
        *disp = v->offset;
        return RBP;
    }
    rip_label  = v->name;
    rip_addend = 0;
    *disp      = 0;
    return RIP;
}

static void gen_addr(Node *n)
{
    switch (n->kind) {
    case ND_VAR: {
        long      d;
        const int b = var_base(n->var, &d);
        lea(RAX, b, d);
        return;
    }
    case ND_DEREF: gen_expr(n->lhs); return;
    case ND_MEMBER:
        gen_addr(n->lhs);
        if (n->member->offset != 0) {
            alu_imm(0, RAX, n->member->offset);
        }
        return;
    case ND_COMMA:
        gen_expr(n->lhs);
        gen_addr(n->rhs);
        return;
    case ND_CALL:
        if (n->ret_buf != NULL) {
            gen_expr(n);
            return;
        }
        break;
    case ND_ASSIGN: case ND_COND: case ND_STMT_EXPR:
        if (n->ty->kind == TY_STRUCT || n->ty->kind == TY_ARRAY) {
            gen_expr(n);
            return;
        }
        break;
    case ND_CAST:
        if (n->lhs->ty->kind == TY_STRUCT || n->lhs->ty->kind == TY_ARRAY) {
            gen_addr(n->lhs);
            return;
        }
        break;
    default: break;
    }
    error_tok(n->tok, "not something that has an address (a bug in cc if this is valid C)");
}

/* A value fetched without the stack: a constant or a plain variable. */
static int is_simple_int(Node *n)
{
    if (n->kind == ND_NUM && is_integer(n->ty)) {
        return 1;
    }
    if (n->kind == ND_VAR && (is_integer(n->ty) || n->ty->kind == TY_PTR)) {
        return 1;
    }
    if (n->kind == ND_CAST && n->lhs->kind == ND_VAR && (is_integer(n->lhs->ty) || n->lhs->ty->kind == TY_PTR) &&
        (is_integer(n->ty) || n->ty->kind == TY_PTR) && n->ty->size == 8 && n->lhs->ty->size == 8) {
        return 1; /* long to a pointer and the like: the same bits */
    }
    return 0;
}

static void gen_simple_int(Node *n, int reg)
{
    if (n->kind == ND_CAST) {
        n = n->lhs;
    }
    if (n->kind == ND_NUM) {
        mov_imm(reg, n->val);
        return;
    }
    long      d;
    const int b = var_base(n->var, &d);
    load_mem(reg, b, d, n->ty);
}

static int is_simple_float(Node *n)
{
    return n->kind == ND_VAR && is_flonum(n->ty);
}

/* The two sides of a binary operator: left in rax, right in rcx (or xmm0 and xmm1). */
static void gen_operands(Node *l, Node *r)
{
    if (is_flonum(l->ty)) {
        gen_expr(l);
        if (is_simple_float(r)) {
            long      d;
            const int b = var_base(r->var, &d);
            loadf_mem(1, b, d, r->ty);
            return;
        }
        pushf();
        gen_expr(r);
        op_reg(0, 0, 0x0F28, 2, 1, 0); /* movaps xmm1, xmm0 */
        popf(0);
        return;
    }
    gen_expr(l);
    if (is_simple_int(r)) {
        gen_simple_int(r, RCX);
        return;
    }
    push();
    gen_expr(r);
    mov_rr(RCX, RAX);
    pop(RAX);
}

/* rax = rax op rcx, for integers of type ty. */
static void arith(int kind, Type *ty)
{
    const int unsig = ty->unsig || ty->kind == TY_PTR;
    switch (kind) {
    case ND_ADD: op_reg(0, 1, 0x01, 1, RCX, RAX); break;
    case ND_SUB: op_reg(0, 1, 0x29, 1, RCX, RAX); break;
    case ND_MUL: op_reg(0, 1, 0x0FAF, 2, RAX, RCX); break;
    case ND_DIV:
    case ND_MOD:
        if (unsig) {
            op_reg(0, 0, 0x31, 1, RDX, RDX); /* xor edx, edx */
            op_reg(0, 1, 0xF7, 1, 6, RCX);   /* div rcx */
        } else {
            byte(0x48), byte(0x99);         /* cqo */
            op_reg(0, 1, 0xF7, 1, 7, RCX);   /* idiv rcx */
        }
        if (kind == ND_MOD) {
            mov_rr(RAX, RDX);
        }
        break;
    case ND_BITAND: op_reg(0, 1, 0x21, 1, RCX, RAX); break;
    case ND_BITOR: op_reg(0, 1, 0x09, 1, RCX, RAX); break;
    case ND_BITXOR: op_reg(0, 1, 0x31, 1, RCX, RAX); break;
    case ND_SHL: op_reg(0, 1, 0xD3, 1, 4, RAX); break;
    case ND_SHR: op_reg(0, 1, 0xD3, 1, unsig ? 5 : 7, RAX); break;
    default: break;
    }
    if (ty->kind != TY_PTR) {
        cast_int(ty);
    }
}

static void arith_float(int kind, Type *ty)
{
    const int pf = ty->kind == TY_FLOAT ? 0xF3 : 0xF2;
    switch (kind) {
    case ND_ADD: op_reg(pf, 0, 0x0F58, 2, 0, 1); break;
    case ND_SUB: op_reg(pf, 0, 0x0F5C, 2, 0, 1); break;
    case ND_MUL: op_reg(pf, 0, 0x0F59, 2, 0, 1); break;
    case ND_DIV: op_reg(pf, 0, 0x0F5E, 2, 0, 1); break;
    default: break;
    }
}

static int new_glabel(void)
{
    return nlabels++;
}

/* Jump to label if cond's truth is want: comparisons jump on their own flags. */
static void gen_branch(Node *c, int label, int want)
{
    switch (c->kind) {
    case ND_NOT: gen_branch(c->lhs, label, !want); return;
    case ND_LOGAND:
        if (!want) {
            gen_branch(c->lhs, label, 0);
            gen_branch(c->rhs, label, 0);
        } else {
            const int skip_l = new_glabel();
            gen_branch(c->lhs, skip_l, 0);
            gen_branch(c->rhs, label, 1);
            place(skip_l);
        }
        return;
    case ND_LOGOR:
        if (want) {
            gen_branch(c->lhs, label, 1);
            gen_branch(c->rhs, label, 1);
        } else {
            const int skip_l = new_glabel();
            gen_branch(c->lhs, skip_l, 1);
            gen_branch(c->rhs, label, 0);
            place(skip_l);
        }
        return;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE: {
        Type *t = c->lhs->ty;
        if (t->kind == TY_ARRAY || t->kind == TY_FUNC) {
            t = pointer_to(ty_void);
        }
        if (is_flonum(t)) {
            gen_operands(c->lhs, c->rhs);
            const int pf = t->kind == TY_FLOAT ? 0 : 0x66;
            if (c->kind == ND_EQ || c->kind == ND_NE) {
                op_reg(pf, 0, 0x0F2E, 2, 0, 1); /* ucomis xmm0, xmm1 */
                const int is_true_eq = c->kind == ND_EQ ? want : !want;
                if (is_true_eq) { /* jump if equal and ordered */
                    const int skip_l = new_glabel();
                    jcc(0xA, skip_l);
                    jcc(4, label);
                    place(skip_l);
                } else { /* jump if not equal or unordered */
                    jcc(0xA, label);
                    jcc(5, label);
                }
                return;
            }
            op_reg(pf, 0, 0x0F2E, 2, 1, 0); /* ucomis xmm1, xmm0: b against a */
            if (c->kind == ND_LT) {
                jcc(want ? 7 : 6, label); /* ja / jbe */
            } else {
                jcc(want ? 3 : 2, label); /* jae / jb */
            }
            return;
        }
        const int unsig = t->unsig || t->kind == TY_PTR;
        if (c->rhs->kind == ND_NUM && is_integer(c->rhs->ty) && c->rhs->val == (int)c->rhs->val) {
            gen_expr(c->lhs);
            if (c->rhs->val == 0 && (c->kind == ND_EQ || c->kind == ND_NE)) {
                op_reg(0, 1, 0x85, 1, RAX, RAX);
            } else {
                alu_imm(7, RAX, c->rhs->val);
            }
        } else {
            gen_operands(c->lhs, c->rhs);
            op_reg(0, 1, 0x39, 1, RCX, RAX); /* cmp rax, rcx */
        }
        int cc;
        switch (c->kind) {
        case ND_EQ: cc = 4; break;
        case ND_NE: cc = 5; break;
        case ND_LT: cc = unsig ? 2 : 0xC; break;
        default: cc = unsig ? 6 : 0xE; break;
        }
        jcc(want ? cc : cc ^ 1, label);
        return;
    }
    default: break;
    }
    gen_expr(c);
    if (is_flonum(c->ty)) {
        gen_cast(c->ty, ty_bool);
        op_reg(0, 0, 0x85, 1, RAX, RAX);
    } else {
        op_reg(0, 1, 0x85, 1, RAX, RAX);
    }
    jcc(want ? 5 : 4, label);
}

static void push_arg(Node *a)
{
    gen_expr(a);
    if (a->ty->kind == TY_STRUCT) {
        const int sz = align_to(a->ty->size, 8);
        sub_rsp(sz);
        depth += sz / 8;
        mov_rr(RDI, RSP);
        copy_bytes(1, a->ty->size);
        return;
    }
    if (is_flonum(a->ty)) {
        pushf();
        return;
    }
    push();
}

static int arg_slots(Type *ty)
{
    return ty->kind == TY_STRUCT ? align_to(ty->size, 8) / 8 : 1;
}

static void gen_call(Node *n)
{
    Node *args[256];
    int   k = 0;
    for (Node *a = n->args; a != NULL; a = a->next) {
        if (k == 256) {
            error_tok(a->tok, "more than 256 arguments");
        }
        args[k++] = a;
    }
    int slots = 0;
    for (int i = k - 1; i >= 0; i--) {
        push_arg(args[i]);
        slots += arg_slots(args[i]->ty);
    }
    if (n->ret_buf != NULL) {
        lea(RAX, RBP, n->ret_buf->offset);
        push();
        slots++;
    }
    if (n->lhs->kind == ND_VAR && n->lhs->var->is_func) {
        byte(0xE8); /* call rel32 */
        add_rel(cur_obj, SEC_TEXT, here(), n->lhs->var->name, -4, R_REL32);
        e32(0);
    } else {
        gen_expr(n->lhs);
        op_reg(0, 0, 0xFF, 1, 2, RAX); /* call rax */
    }
    add_rsp(8 * slots);
    depth -= slots;
    /* an int returned as int: whole, the way the type has it */
    Type *rt = n->ty;
    if (is_integer(rt) && rt->size < 8) {
        cast_int(rt);
    }
}

static void gen_expr(Node *n)
{
    switch (n->kind) {
    case ND_NULL_EXPR: return;
    case ND_NUM:
        if (n->ty->kind == TY_FLOAT) {
            float    f = (float)n->fval;
            uint32_t b;
            memcpy(&b, &f, 4);
            mov_imm(RAX, b);
            op_reg(0x66, 0, 0x0F6E, 2, 0, RAX); /* movd xmm0, eax */
            return;
        }
        if (n->ty->kind == TY_DOUBLE) {
            uint64_t b;
            memcpy(&b, &n->fval, 8);
            mov_imm(RAX, (long)b);
            op_reg(0x66, 1, 0x0F6E, 2, 0, RAX); /* movq xmm0, rax */
            return;
        }
        mov_imm(RAX, n->val);
        return;
    case ND_VAR: {
        Type *ty = n->ty;
        long  d;
        if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_FUNC) {
            gen_addr(n);
            return;
        }
        const int b = var_base(n->var, &d);
        if (is_flonum(ty)) {
            loadf_mem(0, b, d, ty);
        } else {
            load_mem(RAX, b, d, ty);
        }
        return;
    }
    case ND_MEMBER:
        gen_addr(n);
        if (n->member->is_bitfield) {
            load_bitfield(n->member);
            return;
        }
        load(n->ty);
        return;
    case ND_DEREF:
        gen_expr(n->lhs);
        load(n->ty);
        return;
    case ND_ADDR: gen_addr(n->lhs); return;
    case ND_ASSIGN: {
        Node *l = n->lhs;
        if (l->kind == ND_VAR && l->ty->kind != TY_STRUCT && l->ty->kind != TY_ARRAY) {
            /* x = e: no address on the stack */
            gen_expr(n->rhs);
            long      d;
            const int b = var_base(l->var, &d);
            if (is_flonum(l->ty)) {
                storef_mem(0, b, d, l->ty);
            } else {
                store_mem(RAX, b, d, l->ty->kind == TY_BOOL ? 1 : l->ty->size);
            }
            return;
        }
        gen_addr(l);
        push();
        gen_expr(n->rhs);
        pop(RDI);
        if (l->kind == ND_MEMBER && l->member->is_bitfield) {
            store_bitfield(l->member);
            return;
        }
        store(l->ty);
        return;
    }
    case ND_PREINC:
    case ND_POSTINC: {
        Node *l = n->lhs;
        Type *ty = l->ty;
        if (l->kind == ND_VAR) {
            long      d;
            const int b = var_base(l->var, &d);
            load_mem(RAX, b, d, ty);
            alu_imm(0, RAX, n->val);
            if (ty->kind != TY_PTR) {
                cast_int(ty);
            }
            if (b == RIP) {
                rip_label = l->var->name, rip_addend = 0;
            }
            store_mem(RAX, b, d, ty->size);
        } else {
            gen_addr(l);
            mov_rr(RDI, RAX);
            load_mem(RAX, RDI, 0, ty);
            alu_imm(0, RAX, n->val);
            if (ty->kind != TY_PTR) {
                cast_int(ty);
            }
            store_mem(RAX, RDI, 0, ty->size);
        }
        if (n->kind == ND_POSTINC) {
            alu_imm(5, RAX, n->val); /* the value before: the new one less the step */
            if (ty->kind != TY_PTR) {
                cast_int(ty);
            }
        }
        return;
    }
    case ND_CAST:
        gen_expr(n->lhs);
        gen_cast(n->lhs->ty, n->ty);
        return;
    case ND_MEMZERO: {
        long      d;
        const int b = var_base(n->var, &d);
        lea(RDI, b, d);
        op_reg(0, 0, 0x31, 1, RAX, RAX);
        mov_imm(RCX, n->var->ty->size);
        byte(0xF3), byte(0xAA); /* rep stosb */
        return;
    }
    case ND_COND: {
        const int els = new_glabel(), end = new_glabel();
        gen_branch(n->cond, els, 0);
        gen_expr(n->then);
        jmp(end);
        place(els);
        gen_expr(n->els);
        place(end);
        return;
    }
    case ND_NOT:
    case ND_LOGAND:
    case ND_LOGOR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE: {
        if ((n->kind == ND_EQ || n->kind == ND_NE || n->kind == ND_LT || n->kind == ND_LE) && !is_flonum(n->lhs->ty)) {
            /* a comparison's value: setcc on its flags */
            Type *t = n->lhs->ty;
            if (t->kind == TY_ARRAY || t->kind == TY_FUNC) {
                t = pointer_to(ty_void);
            }
            const int unsig = t->unsig || t->kind == TY_PTR;
            gen_operands(n->lhs, n->rhs);
            op_reg(0, 1, 0x39, 1, RCX, RAX);
            setcc(n->kind == ND_EQ ? 4 : n->kind == ND_NE ? 5 : n->kind == ND_LT ? (unsig ? 2 : 0xC) : (unsig ? 6 : 0xE));
            return;
        }
        const int f = new_glabel(), end = new_glabel();
        gen_branch(n, f, 0);
        mov_imm(RAX, 1);
        jmp(end);
        place(f);
        mov_imm(RAX, 0);
        place(end);
        return;
    }
    case ND_BITNOT:
        gen_expr(n->lhs);
        op_reg(0, 1, 0xF7, 1, 2, RAX); /* not rax */
        cast_int(n->ty);
        return;
    case ND_NEG:
        gen_expr(n->lhs);
        if (is_flonum(n->ty)) {
            if (n->ty->kind == TY_FLOAT) {
                mov_imm(RAX, 0x80000000L);
                op_reg(0x66, 0, 0x0F6E, 2, 1, RAX); /* movd xmm1, eax */
                op_reg(0, 0, 0x0F57, 2, 0, 1);      /* xorps xmm0, xmm1 */
            } else {
                mov_imm(RAX, (long)(1ULL << 63));
                op_reg(0x66, 1, 0x0F6E, 2, 1, RAX); /* movq xmm1, rax */
                op_reg(0x66, 0, 0x0F57, 2, 0, 1);   /* xorpd xmm0, xmm1 */
            }
            return;
        }
        op_reg(0, 1, 0xF7, 1, 3, RAX); /* neg rax */
        cast_int(n->ty);
        return;
    case ND_COMMA:
        gen_expr(n->lhs);
        gen_expr(n->rhs);
        return;
    case ND_STMT_EXPR:
        for (Node *s = n->body; s != NULL; s = s->next) {
            gen_stmt(s);
        }
        return;
    case ND_CALL: gen_call(n); return;
    case ND_SYSCALL: {
        int k = 0;
        for (Node *a = n->args; a != NULL; a = a->next, k++) {
            gen_expr(a);
            push();
        }
        static const int regs[4] = { RAX, RDI, RSI, RDX };
        for (int i = k - 1; i >= 0; i--) {
            pop(regs[i]);
        }
        byte(0xCD), byte(0x80); /* int 0x80 */
        return;
    }
    case ND_VA_START: {
        gen_addr(n->lhs);
        mov_rr(RDI, RAX);
        lea(RAX, RBP, 16 + (gen_fn->ret_ptr ? 8 : 0) + gen_fn->params_size);
        store_mem(RAX, RDI, 0, 8);
        return;
    }
    case ND_SETJMP: {
        const int land = new_glabel(), end = new_glabel();
        gen_expr(n->lhs);
        store_mem(RBP, RAX, 0, 8);
        /* lea rcx, [rip + land] */
        byte(0x48), byte(0x8D), byte(0x0D);
        jump_to(land);
        store_mem(RCX, RAX, 8, 8);
        store_mem(RSP, RAX, 16, 8);
        op_reg(0, 0, 0x31, 1, RAX, RAX);
        jmp(end);
        place(land); /* longjmp comes here with its value in rax */
        place(end);
        return;
    }
    case ND_LONGJMP: {
        gen_expr(n->rhs);
        push();
        gen_expr(n->lhs);
        mov_rr(RDI, RAX);
        pop(RAX);
        op_reg(0, 1, 0x85, 1, RAX, RAX);
        byte(0x75), byte(0x05); /* jnz +5 */
        mov_imm(RAX, 1);        /* 5 bytes: mov eax, 1 */
        load_mem(RBP, RDI, 0, ty_ulong);
        load_mem(RSP, RDI, 16, ty_ulong);
        op_mem(0, 0, 0xFF, 1, 4, RDI, 8); /* jmp [rdi + 8] */
        return;
    }
    case ND_SQRT:
        gen_expr(n->lhs);
        op_reg(0xF2, 0, 0x0F51, 2, 0, 0); /* sqrtsd xmm0, xmm0 */
        return;
    case ND_TRAP: byte(0x0F), byte(0x0B); return; /* ud2 */
    case ND_MEMCPY:
    case ND_MEMSET:
        gen_expr(n->cond);
        push();
        gen_expr(n->rhs);
        push();
        gen_expr(n->lhs);
        mov_rr(RDI, RAX);
        pop(n->kind == ND_MEMCPY ? RSI : RAX);
        pop(RCX);
        byte(0x57); /* push rdi: the destination, the value */
        byte(0xF3), byte(n->kind == ND_MEMCPY ? 0xA4 : 0xAA);
        byte(0x58);
        return;
    default: break;
    }
    /* A binary operator. */
    gen_operands(n->lhs, n->rhs);
    if (is_flonum(n->ty)) {
        arith_float(n->kind, n->ty);
        return;
    }
    arith(n->kind, n->ty);
}

static void gen_stmt(Node *n)
{
    switch (n->kind) {
    case ND_RETURN:
        if (n->lhs != NULL) {
            gen_expr(n->lhs);
            if (gen_fn->ret_ptr) {
                load_mem(RDI, RBP, 16, ty_ulong);
                copy_bytes(1, n->lhs->ty->size);
                load_mem(RAX, RBP, 16, ty_ulong);
            }
        }
        jmp(return_label);
        return;
    case ND_EXPR_STMT: gen_expr(n->lhs); return;
    case ND_BLOCK:
        for (Node *s = n->body; s != NULL; s = s->next) {
            gen_stmt(s);
        }
        return;
    case ND_IF: {
        const int els = new_glabel(), end = new_glabel();
        gen_branch(n->cond, els, 0);
        gen_stmt(n->then);
        if (n->els != NULL) {
            jmp(end);
        }
        place(els);
        if (n->els != NULL) {
            gen_stmt(n->els);
        }
        place(end);
        return;
    }
    case ND_FOR: {
        const int top = new_glabel(), body = new_glabel();
        if (n->init != NULL) {
            gen_stmt(n->init);
        }
        /* the test at the bottom: one jump a time round */
        jmp(n->cont == 0 && 0 ? body : top);
        place(body);
        gen_stmt(n->then);
        place(n->cont);
        if (n->inc != NULL) {
            gen_expr(n->inc);
        }
        place(top);
        if (n->cond != NULL) {
            gen_branch(n->cond, body, 1);
        } else {
            jmp(body);
        }
        place(n->brk);
        return;
    }
    case ND_DO: {
        const int top = new_glabel();
        place(top);
        gen_stmt(n->then);
        place(n->cont);
        gen_branch(n->cond, top, 1);
        place(n->brk);
        return;
    }
    case ND_SWITCH: {
        gen_expr(n->cond);
        const int is32 = n->cond->ty->size == 4;
        for (Node *c = n->cases; c != NULL; c = c->case_next) {
            if (c->case_end != c->val) {
                /* a range: rax - a, unsigned, at most b - a */
                mov_rr(RCX, RAX);
                if (c->val == (int)c->val) {
                    alu_imm(5, RCX, c->val);
                } else {
                    mov_imm(RDX, c->val);
                    op_reg(0, 1, 0x29, 1, RDX, RCX);
                }
                const long span = (long)((unsigned long)c->case_end - (unsigned long)c->val);
                if (is32) {
                    op_reg(0, 0, 0x89, 1, RCX, RCX); /* mov ecx, ecx */
                }
                mov_imm(RDX, span);
                op_reg(0, 1, 0x39, 1, RDX, RCX); /* cmp rcx, rdx */
                jcc(6, c->label);                /* jbe */
                continue;
            }
            if (c->val == (int)c->val) {
                alu_imm(7, RAX, c->val);
            } else {
                mov_imm(RCX, c->val);
                op_reg(0, 1, 0x39, 1, RCX, RAX);
            }
            jcc(4, c->label);
        }
        jmp(n->dflt != NULL ? n->dflt->label : n->brk);
        gen_stmt(n->then);
        place(n->brk);
        return;
    }
    case ND_CASE:
        place(n->label);
        gen_stmt(n->lhs);
        return;
    case ND_BREAK:
    case ND_CONTINUE:
    case ND_GOTO: jmp(n->label); return;
    case ND_LABEL:
        place(n->label);
        gen_stmt(n->lhs);
        return;
    default: gen_expr(n); return;
    }
}

/* Places for the locals below rbp, and for the parameters above it. */
static void assign_offsets(Obj *f)
{
    int off = 16 + (f->ret_ptr ? 8 : 0);
    for (Obj *p = f->params; p != NULL; p = p->next) {
        p->offset = off;
        off += arg_slots(p->ty) * 8;
    }
    f->params_size = off - 16 - (f->ret_ptr ? 8 : 0);
    int bottom     = 0;
    for (Obj *v = f->locals; v != NULL; v = v->next) {
        int al = v->align > 0 ? v->align : 1;
        if (al > 16) {
            al = 16;
        }
        bottom    = align_to(bottom + v->ty->size, al);
        v->offset = -bottom;
    }
    f->stack_size = align_to(bottom, 16);
}

static void gen_function(Obj *f)
{
    assign_offsets(f);
    gen_fn = f;
    add_sym(cur_obj, f->name, SEC_TEXT, here(), 0, f->is_static, 16);
    const int start = here();
    jumps           = NULL;
    depth           = 0;
    return_label    = new_glabel();
    byte(0x55);              /* push rbp */
    mov_rr(RBP, RSP);        /* mov rbp, rsp */
    if (f->stack_size > 0) {
        sub_rsp(f->stack_size);
    }
    gen_stmt(f->body);
    op_reg(0, 0, 0x31, 1, RAX, RAX); /* falling off the end: 0, as main's is */
    place(return_label);
    mov_rr(RSP, RBP);
    byte(0x5D), byte(0xC3); /* pop rbp; ret */
    for (Jump *j = jumps; j != NULL; j = j->next) {
        if (j->label >= label_cap || label_at[j->label] < 0) {
            error_tok(f->tok, "a jump to nowhere in %s (a bug in cc)", f->src_name);
        }
        patch32(j->at, (uint32_t)(label_at[j->label] - (j->at + 4)));
    }
    /* the size, for the symbol */
    for (int i = 0; i < cur_obj->nsyms; i++) {
        if (cur_obj->syms[i].section == SEC_TEXT && cur_obj->syms[i].offset == start &&
            strcmp(cur_obj->syms[i].name, f->name) == 0) {
            cur_obj->syms[i].size = here() - start;
        }
    }
    gen_fn = NULL;
}

/* The program's entry: argc, argv and envp to main as its arguments, its answer to exit. */
static void gen_entry(void)
{
    add_sym(cur_obj, "_start", SEC_TEXT, here(), 0, 0, 16);
    load_mem(RDI, RSP, 0, ty_ulong);  /* argc */
    lea(RSI, RSP, 8);                 /* argv */
    /* envp = argv + argc + 1 */
    byte(0x48), byte(0x8D), byte(0x54), byte(0xFE), byte(0x08); /* lea rdx, [rsi + rdi*8 + 8] */
    byte(0x52), byte(0x56), byte(0x57);                         /* push rdx; push rsi; push rdi */
    byte(0xE8);
    add_rel(cur_obj, SEC_TEXT, here(), entry_symbol, -4, R_REL32);
    e32(0);
    byte(0x50); /* push rax: main's answer, exit's argument */
    byte(0xE8);
    add_rel(cur_obj, SEC_TEXT, here(), "exit", -4, R_REL32);
    e32(0);
    byte(0x0F), byte(0x0B); /* ud2: exit does not come back */
}

/* Every live function into the text, in the order they were defined. */
static void codegen_functions(int with_entry)
{
    text = &cur_obj->text;
    if (with_entry) {
        gen_entry();
    }
    for (int i = 0; i < nfuncs; i++) {
        Obj *f = func_order[i];
        if (f->is_definition && f->live && f->body != NULL) {
            gen_function(f);
        }
    }
}
