/* The bytecode: what js_compile.c writes and js_vm.c runs.
 *
 * A stack machine. Each instruction is one byte and its operands, little
 * endian; a jump's is a signed 32-bit distance from the end of the
 * instruction. The columns: the name, the operands' shape, and how many
 * values it takes from the stack and leaves there (-1 where the operand
 * says: a call takes its arguments). The compiler works out every
 * function's deepest stack from this table, so the two cannot disagree.
 *
 * Operand shapes: N none, B u8, H u16, W u32, J i32 jump, HW u16 then u32,
 * WB u32 then u8, HH u16 u16, WH u32 u16, JB jump then u8, CN a call: u16
 * count then u32 name. */
#ifndef NYRF_JS_OP_H
#define NYRF_JS_OP_H

enum { F_N, F_B, F_H, F_W, F_J, F_HW, F_WB, F_HH, F_WH, F_JB, F_CN };

#define JS_OPS(X)                                                                                      \
    X(UNDEF, N, 0, 1) X(NULL, N, 0, 1) X(TRUE, N, 0, 1) X(FALSE, N, 0, 1) X(INT, W, 0, 1)            \
    X(CONST, W, 0, 1) X(THIS, N, 0, 1) X(NEW_TARGET, N, 0, 1) X(CALLEE, N, 0, 1)                     \
    X(EMPTY_OBJ, N, 0, 1) X(EMPTY_ARR, N, 0, 1)                                                     \
    X(POP, N, 1, 0) X(DUP, N, 1, 2) X(DUP2, N, 2, 4) X(SWAP, N, 2, 2) X(ROT3, N, 3, 3)               \
    X(ROT4, N, 4, 4) X(OVER, N, 2, 3) X(NIP, N, 2, 1)                                               \
    X(GET_LOC, H, 0, 1) X(PUT_LOC, H, 1, 0) X(SET_LOC, H, 1, 1) X(GET_LOC_CHK, HW, 0, 1)             \
    X(PUT_LOC_CHK, HW, 1, 0) X(TDZ_LOC, H, 0, 0)                                                     \
    X(GET_BOX, H, 0, 1) X(PUT_BOX, H, 1, 0) X(SET_BOX, H, 1, 1) X(GET_BOX_CHK, HW, 0, 1)             \
    X(PUT_BOX_CHK, HW, 1, 0) X(NEW_BOX, H, 0, 0) X(NEW_BOX_UNDEF, H, 0, 0) X(COPY_BOX, H, 0, 0)      \
    X(BOX_SLOT, H, 0, 0)                                                                            \
    X(GET_UPV, H, 0, 1) X(PUT_UPV, H, 1, 0) X(SET_UPV, H, 1, 1) X(GET_UPV_CHK, HW, 0, 1)             \
    X(PUT_UPV_CHK, HW, 1, 0)                                                                         \
    X(GET_GLOBAL, W, 0, 1) X(GET_GLOBAL_TYPEOF, W, 0, 1) X(PUT_GLOBAL, W, 1, 0)                      \
    X(SET_GLOBAL, W, 1, 1) X(DEF_VAR, W, 0, 0) X(DEF_FUNC, W, 1, 0) X(DEF_LEX, WB, 0, 0)             \
    X(INIT_LEX, W, 1, 0) X(DELETE_GLOBAL, W, 0, 1)                                                   \
    X(GET_FIELD, W, 1, 1) X(GET_FIELD2, W, 1, 2) X(PUT_FIELD, W, 2, 1) X(GET_ELEM, N, 2, 1)          \
    X(GET_ELEM2, N, 2, 2) X(PUT_ELEM, N, 3, 1) X(DELETE_FIELD, W, 1, 1) X(DELETE_ELEM, N, 2, 1)      \
    X(IN, N, 2, 1) X(INSTANCEOF, N, 2, 1) X(DEFINE_FIELD, W, 2, 1) X(DEFINE_ELEM, N, 3, 1)           \
    X(DEFINE_METHOD, WB, 2, 1) X(DEFINE_METHOD_ELEM, B, 3, 1) X(SET_PROTO, N, 2, 1)                 \
    X(COPY_PROPS, N, 2, 1) X(OBJ_REST, H, -1, 1) X(GET_SUPER_FIELD, W, 1, 1) X(GET_SUPER_ELEM, N, 2, 1) \
    X(PUT_SUPER_FIELD, W, 2, 1) X(PUT_SUPER_ELEM, N, 3, 1) X(SUPER_CALL, H, -1, 1)                   \
    X(SUPER_CALL_SPREAD, N, 1, 1) X(SUPER_CALL_FORWARD, N, 0, 1) X(INIT_FIELDS, N, 0, 0)            \
    X(CALL, CN, -1, 1) X(CALL_METHOD, CN, -1, 1) X(NEW, CN, -1, 1) X(CALL_SPREAD, W, 2, 1)           \
    X(CALL_METHOD_SPREAD, W, 3, 1) X(NEW_SPREAD, W, 2, 1) X(RETURN, N, 1, 0) X(RETURN_UNDEF, N, 0, 0) \
    X(ADD, N, 2, 1) X(SUB, N, 2, 1) X(MUL, N, 2, 1) X(DIV, N, 2, 1) X(MOD, N, 2, 1) X(POW, N, 2, 1)   \
    X(BAND, N, 2, 1) X(BOR, N, 2, 1) X(BXOR, N, 2, 1) X(SHL, N, 2, 1) X(SAR, N, 2, 1) X(SHR, N, 2, 1) \
    X(NEG, N, 1, 1) X(PLUS, N, 1, 1) X(BNOT, N, 1, 1) X(NOT, N, 1, 1) X(TYPEOF, N, 1, 1)             \
    X(VOID, N, 1, 1) X(INC, N, 1, 1) X(DEC, N, 1, 1) X(TONUM, N, 1, 1) X(EQ, N, 2, 1) X(NE, N, 2, 1)  \
    X(SEQ, N, 2, 1) X(SNE, N, 2, 1) X(LT, N, 2, 1) X(LE, N, 2, 1) X(GT, N, 2, 1) X(GE, N, 2, 1)       \
    X(TO_PROPKEY, N, 1, 1) X(TO_STRING, N, 1, 1)                                                     \
    X(JMP, J, 0, 0) X(JF, J, 1, 0) X(JT, J, 1, 0) X(JF_KEEP, J, 1, 0) X(JT_KEEP, J, 1, 0)             \
    X(JNN_KEEP, J, 1, 0) X(JNULLISH, J, 1, 0) X(JNULLISH2, J, 2, 0) X(JNOTUNDEF, J, 1, 0)            \
    X(TRY, JB, 0, 0) X(TRY_END, N, 0, 0) X(THROW, N, 1, 0) X(THROW_REF, W, 0, 0)                     \
    X(THROW_CONST, W, 0, 0) X(THROW_TYPE, W, 0, 0)                                                   \
    X(FOR_IN_START, N, 1, 1) X(FOR_IN_NEXT, J, 0, 1) X(GET_ITER, N, 1, 2) X(GET_ASYNC_ITER, N, 1, 2)  \
    X(ITER_NEXT, J, 0, 1) X(ITER_CLOSE, N, 2, 0) X(ITER_CLOSE_QUIET, N, 2, 0) X(DSTEP, N, 0, 1)      \
    X(DREST, N, 0, 1)                                                                               \
    X(DCLOSE, N, 3, 0) X(ASYNC_ITER_NEXT, N, 0, 1) X(ASYNC_ITER_RESULT, J, 1, 1)                     \
    X(INITIAL_YIELD, N, 0, 0) X(YIELD, N, 1, 1) X(YIELD_STAR, N, 3, 1) X(AWAIT, N, 1, 1)             \
    X(CLOSURE, W, 0, 1) X(CLASS, WB, -1, 2) X(SET_FIELDS, N, 3, 2) X(CALL_STATIC_INIT, N, 2, 1)      \
    X(TEMPLATE_OBJ, W, 0, 1) X(REGEXP, W, 0, 1) X(ARRAY_FROM, H, -1, 1) X(ARRAY_APPEND, N, 2, 1)     \
    X(ARRAY_HOLE, N, 1, 1) X(ARRAY_SPREAD, N, 2, 1) X(ARGUMENTS, N, 0, 1) X(REST, H, 0, 1)            \
    X(REQUIRE_COERCIBLE, N, 1, 1) X(NEW_PRIVATE, W, 0, 1) X(HAS_PRIVATE, N, 2, 1)                     \
    X(SET_NAME, W, 1, 1) X(SET_NAME_KEY, N, 2, 2) X(NOP, N, 0, 0)

enum {
#define X(name, fmt, pop, push) OP_##name,
    JS_OPS(X)
#undef X
    OP_COUNT
};

#endif /* NYRF_JS_OP_H */
