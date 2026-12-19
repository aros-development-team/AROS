/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the code generator for riscv64 (m68kjit_backend.h).
    It implements the operations of the portable code generator
    (workbench/libs/m68kjit/m68kjit_vemit.h) in RV64 code, with the Zba and
    Zbb extensions of the RVA22U64 profile AROS builds for, and its glue.

    32-bit values are kept in 64-bit registers sign-extended, as the RV64
    32-bit instructions leave them; sign extension keeps both the signed and
    the unsigned order, so the 64-bit compares and branches serve 32-bit
    values too.
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef M68KJIT_TEST_SEAMS
#include <stdio.h>              /* the encoder self test of the host checks */
#endif
#include "m68kjit_vemit.h"
#include "m68kjit_platform.h"

/* translated code runs on riscv64, where the platform can run it */
#if defined(__riscv) && __riscv_xlen == 64 && M68KJIT_PLAT_RUNS
#define HJ_RUNS 1
#else
#define HJ_RUNS 0
#endif

const char hjb_engine_name[] = "m68kjit 1.0 (riscv64 translator)";

/* ------------------------------------------------------------------
   Host registers
   ------------------------------------------------------------------ */

/* D0-D7 live in a0-a7, A0-A6 in t0-t6 and A7 in ra: the caller-saved
   registers, which the glue stores to the state around a call into C and
   loads again. s0-s11 are callee-saved and hold the state, 68k memory,
   the flags, the fast access limit and temporaries. The glue saves them on
   entry. The limit is mem_size - 3. A successful host write overlapping a
   read/write host range sets the limit to 0 until run cleanup.
   gp and tp stay the system's. */
#define X_ZERO 0
#define X_RA   1
#define X_SP   2
#define R_STATE 8       /* s0 */
#define R_MEM   9       /* s1 */
#define R_FLAGS 18      /* s2 */
#define R_LIMIT 19      /* s3 */

static const uint8_t vreg_x[V_NREGS] =
{
    10, 11, 12, 13, 14, 15, 16, 17,         /* D0-D7: a0-a7 */
    5, 6, 7, 28, 29, 30, 31, 1,             /* A0-A7: t0-t2, t3-t6, ra */
    20,                                     /* V_ADDR:  s4 */
    21,                                     /* V_VAL:   s5 */
    22,                                     /* V_SRC:   s6 */
    23,                                     /* V_SCR:   s7, also the link of a slow call */
    24,                                     /* V_F1:    s8 */
    25,                                     /* V_F2:    s9 */
    26,                                     /* V_RES:   s10 */
    27,                                     /* V_T1:    s11 */
    R_FLAGS,                                /* V_FLAGS: s2 */
    X_ZERO                                  /* V_ZERO */
};

#define X(v) ((int)vreg_x[(v)])
#define R_T1   27
#define R_SCR  23

/* ------------------------------------------------------------------
   RV64 encodings
   ------------------------------------------------------------------ */

enum { OPC_LOAD = 0x03, OPC_OPIMM = 0x13, OPC_AUIPC = 0x17, OPC_OPIMM32 = 0x1B, OPC_STORE = 0x23,
       OPC_OP = 0x33, OPC_LUI = 0x37, OPC_OP32 = 0x3B, OPC_BRANCH = 0x63, OPC_JALR = 0x67,
       OPC_JAL = 0x6F };

static uint32_t rv_r(int f7, int rs2, int rs1, int f3, int rd, int opc)
{
    return (uint32_t)f7 << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 | (uint32_t)f3 << 12 |
           (uint32_t)rd << 7 | (uint32_t)opc;
}

static uint32_t rv_i(int32_t imm, int rs1, int f3, int rd, int opc)
{
    return ((uint32_t)imm & 0xFFFu) << 20 | (uint32_t)rs1 << 15 | (uint32_t)f3 << 12 |
           (uint32_t)rd << 7 | (uint32_t)opc;
}

static uint32_t rv_s(int32_t imm, int rs2, int rs1, int f3)
{
    return ((uint32_t)imm >> 5 & 0x7Fu) << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 |
           (uint32_t)f3 << 12 | ((uint32_t)imm & 0x1Fu) << 7 | OPC_STORE;
}

static uint32_t rv_b(int32_t off, int rs2, int rs1, int f3)
{
    uint32_t i = (uint32_t)off;

    return (i >> 12 & 1u) << 31 | (i >> 5 & 0x3Fu) << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 |
           (uint32_t)f3 << 12 | (i >> 1 & 0xFu) << 8 | (i >> 11 & 1u) << 7 | OPC_BRANCH;
}

static uint32_t rv_j(int32_t off, int rd)
{
    uint32_t i = (uint32_t)off;

    return (i >> 20 & 1u) << 31 | (i >> 1 & 0x3FFu) << 21 | (i >> 11 & 1u) << 20 |
           (i >> 12 & 0xFFu) << 12 | (uint32_t)rd << 7 | OPC_JAL;
}

static uint32_t rv_u(uint32_t imm20, int rd, int opc)
{
    return (imm20 & 0xFFFFFu) << 12 | (uint32_t)rd << 7 | (uint32_t)opc;
}

/* R type, OP and OP-32 */
static uint32_t rv_add(int rd, int a, int b)   { return rv_r(0x00, b, a, 0, rd, OPC_OP); }
static uint32_t rv_sub(int rd, int a, int b)   { return rv_r(0x20, b, a, 0, rd, OPC_OP); }
static uint32_t rv_sll(int rd, int a, int b)   { return rv_r(0x00, b, a, 1, rd, OPC_OP); }
static uint32_t rv_slt(int rd, int a, int b)   { return rv_r(0x00, b, a, 2, rd, OPC_OP); }
static uint32_t rv_sltu(int rd, int a, int b)  { return rv_r(0x00, b, a, 3, rd, OPC_OP); }
static uint32_t rv_xor(int rd, int a, int b)   { return rv_r(0x00, b, a, 4, rd, OPC_OP); }
static uint32_t rv_srl(int rd, int a, int b)   { return rv_r(0x00, b, a, 5, rd, OPC_OP); }
static uint32_t rv_sra(int rd, int a, int b)   { return rv_r(0x20, b, a, 5, rd, OPC_OP); }
static uint32_t rv_or(int rd, int a, int b)    { return rv_r(0x00, b, a, 6, rd, OPC_OP); }
static uint32_t rv_and(int rd, int a, int b)   { return rv_r(0x00, b, a, 7, rd, OPC_OP); }
static uint32_t rv_mul(int rd, int a, int b)   { return rv_r(0x01, b, a, 0, rd, OPC_OP); }
static uint32_t rv_div(int rd, int a, int b)   { return rv_r(0x01, b, a, 4, rd, OPC_OP); }
static uint32_t rv_divu(int rd, int a, int b)  { return rv_r(0x01, b, a, 5, rd, OPC_OP); }
static uint32_t rv_rem(int rd, int a, int b)   { return rv_r(0x01, b, a, 6, rd, OPC_OP); }
static uint32_t rv_remu(int rd, int a, int b)  { return rv_r(0x01, b, a, 7, rd, OPC_OP); }
static uint32_t rv_andn(int rd, int a, int b)  { return rv_r(0x20, b, a, 7, rd, OPC_OP); }     /* Zbb */
static uint32_t rv_addw(int rd, int a, int b)  { return rv_r(0x00, b, a, 0, rd, OPC_OP32); }
static uint32_t rv_subw(int rd, int a, int b)  { return rv_r(0x20, b, a, 0, rd, OPC_OP32); }
static uint32_t rv_sllw(int rd, int a, int b)  { return rv_r(0x00, b, a, 1, rd, OPC_OP32); }
static uint32_t rv_srlw(int rd, int a, int b)  { return rv_r(0x00, b, a, 5, rd, OPC_OP32); }
static uint32_t rv_sraw(int rd, int a, int b)  { return rv_r(0x20, b, a, 5, rd, OPC_OP32); }
static uint32_t rv_mulw(int rd, int a, int b)  { return rv_r(0x01, b, a, 0, rd, OPC_OP32); }
static uint32_t rv_rorw(int rd, int a, int b)  { return rv_r(0x30, b, a, 5, rd, OPC_OP32); }   /* Zbb */
static uint32_t rv_add_uw(int rd, int a, int b) { return rv_r(0x04, b, a, 0, rd, OPC_OP32); }  /* Zba */
static uint32_t rv_zext_h(int rd, int a)       { return rv_r(0x04, 0, a, 4, rd, OPC_OP32); }   /* Zbb */

/* I type */
static uint32_t rv_addi(int rd, int a, int32_t i)  { return rv_i(i, a, 0, rd, OPC_OPIMM); }
static uint32_t rv_sltiu(int rd, int a, int32_t i) { return rv_i(i, a, 3, rd, OPC_OPIMM); }
static uint32_t rv_xori(int rd, int a, int32_t i)  { return rv_i(i, a, 4, rd, OPC_OPIMM); }
static uint32_t rv_ori(int rd, int a, int32_t i)   { return rv_i(i, a, 6, rd, OPC_OPIMM); }
static uint32_t rv_andi(int rd, int a, int32_t i)  { return rv_i(i, a, 7, rd, OPC_OPIMM); }
static uint32_t rv_slli(int rd, int a, int s)      { return rv_i(s & 63, a, 1, rd, OPC_OPIMM); }
static uint32_t rv_srli(int rd, int a, int s)      { return rv_i(s & 63, a, 5, rd, OPC_OPIMM); }
static uint32_t rv_srai(int rd, int a, int s)      { return rv_i(0x400 | (s & 63), a, 5, rd, OPC_OPIMM); }
static uint32_t rv_addiw(int rd, int a, int32_t i) { return rv_i(i, a, 0, rd, OPC_OPIMM32); }
static uint32_t rv_slliw(int rd, int a, int s)     { return rv_i(s & 31, a, 1, rd, OPC_OPIMM32); }
static uint32_t rv_srliw(int rd, int a, int s)     { return rv_i(s & 31, a, 5, rd, OPC_OPIMM32); }
static uint32_t rv_sraiw(int rd, int a, int s)     { return rv_i(0x400 | (s & 31), a, 5, rd, OPC_OPIMM32); }
static uint32_t rv_roriw(int rd, int a, int s)     { return rv_i(0x600 | (s & 31), a, 5, rd, OPC_OPIMM32); }   /* Zbb */
static uint32_t rv_clzw(int rd, int a)             { return rv_i(0x600, a, 1, rd, OPC_OPIMM32); }   /* Zbb */
static uint32_t rv_sext_b(int rd, int a)           { return rv_i(0x604, a, 1, rd, OPC_OPIMM); }     /* Zbb */
static uint32_t rv_sext_h(int rd, int a)           { return rv_i(0x605, a, 1, rd, OPC_OPIMM); }     /* Zbb */
static uint32_t rv_jalr(int rd, int a, int32_t i)  { return rv_i(i, a, 0, rd, OPC_JALR); }

/* loads: 0 lb, 1 lh, 2 lw, 3 ld, 4 lbu, 5 lhu, 6 lwu; stores: 0 sb ... 3 sd */
static uint32_t rv_load(int f3, int rd, int base, int32_t off) { return rv_i(off, base, f3, rd, OPC_LOAD); }
static uint32_t rv_store(int f3, int rs, int base, int32_t off) { return rv_s(off, rs, base, f3); }

#define RV_FENCE_I 0x0000100Fu
#define RV_RET     0x00008067u      /* jalr x0, 0(ra) */

/* branch funct3 */
enum { BR_EQ = 0, BR_NE = 1, BR_LT = 4, BR_GE = 5, BR_LTU = 6, BR_GEU = 7 };

static void put_insn(struct VEmit *e, uint32_t w)
{
    put32(e, w);
}

static int fits12(int32_t v) { return v >= -2048 && v <= 2047; }

/* ------------------------------------------------------------------
   Data operations
   ------------------------------------------------------------------ */

/* rd = imm, sign-extended to 64 bits. */
static void rv_li(struct VEmit *e, int rd, uint32_t imm)
{
    int32_t v = (int32_t)imm, lo = (int32_t)((uint32_t)v << 20) >> 20;
    uint32_t hi = ((uint32_t)v - (uint32_t)lo) >> 12;

    if (fits12(v))
    {
        put_insn(e, rv_addi(rd, X_ZERO, v));
        return;
    }
    put_insn(e, rv_u(hi, rd, OPC_LUI));
    if (lo)
        put_insn(e, rv_addiw(rd, rd, lo));
}

static void v_movi(struct VEmit *e, int rd, uint32_t imm)
{
    rv_li(e, X(rd), imm);
}

static void v_mov(struct VEmit *e, int rd, int rs)
{
    if (X(rd) != X(rs))
        put_insn(e, rv_addi(X(rd), X(rs), 0));
}

static void v_alu(struct VEmit *e, int op, int rd, int ra, int rb)
{
    int d = X(rd), a = X(ra), b = X(rb);

    switch (op)
    {
    case V_ADD: put_insn(e, rv_addw(d, a, b)); break;
    case V_SUB: put_insn(e, rv_subw(d, a, b)); break;
    case V_AND: put_insn(e, rv_and(d, a, b)); break;
    case V_OR:  put_insn(e, rv_or(d, a, b)); break;
    case V_XOR: put_insn(e, rv_xor(d, a, b)); break;
    case V_ANDN: put_insn(e, rv_andn(d, a, b)); break;
    case V_SHL: put_insn(e, rv_sllw(d, a, b)); break;
    case V_SHR: put_insn(e, rv_srlw(d, a, b)); break;
    case V_SAR: put_insn(e, rv_sraw(d, a, b)); break;
    case V_ROR: put_insn(e, rv_rorw(d, a, b)); break;
    case V_MUL: put_insn(e, rv_mulw(d, a, b)); break;
    default: e->bad = 1; break;
    }
}

static void v_alui(struct VEmit *e, int op, int rd, int ra, uint32_t imm)
{
    int d = X(rd), a = X(ra);
    int32_t v = (int32_t)imm;

    switch (op)
    {
    case V_ADD:
    case V_SUB:
        if (op == V_SUB)
            v = (int32_t)(0u - imm);
        if (fits12(v))
            put_insn(e, rv_addiw(d, a, v));
        else
        {
            rv_li(e, R_T1, (uint32_t)v);
            put_insn(e, rv_addw(d, a, R_T1));
        }
        return;
    case V_ANDN:
        v = (int32_t)~imm;
        /* fall through */
    case V_AND:
    case V_OR:
    case V_XOR:
        if (fits12(v))
            put_insn(e, op == V_OR ? rv_ori(d, a, v) : op == V_XOR ? rv_xori(d, a, v) : rv_andi(d, a, v));
        else
        {
            rv_li(e, R_T1, (uint32_t)v);
            put_insn(e, op == V_OR ? rv_or(d, a, R_T1) : op == V_XOR ? rv_xor(d, a, R_T1) : rv_and(d, a, R_T1));
        }
        return;
    case V_SHL: put_insn(e, rv_slliw(d, a, (int)(imm & 31))); return;
    case V_SHR: put_insn(e, rv_srliw(d, a, (int)(imm & 31))); return;
    case V_SAR: put_insn(e, rv_sraiw(d, a, (int)(imm & 31))); return;
    case V_ROR: put_insn(e, rv_roriw(d, a, (int)(imm & 31))); return;
    default:
        rv_li(e, R_T1, imm);
        v_alu(e, op, rd, ra, V_T1);
        return;
    }
}

static void v_ext(struct VEmit *e, int kind, int rd, int rs)
{
    int d = X(rd), s = X(rs);

    switch (kind)
    {
    case V_SX8: put_insn(e, rv_sext_b(d, s)); break;
    case V_SX16: put_insn(e, rv_sext_h(d, s)); break;
    case V_ZX8: put_insn(e, rv_andi(d, s, 255)); break;
    default: put_insn(e, rv_zext_h(d, s)); break;
    }
}

/* rd = (a cond b), compares of 64 bits; 32-bit values compare the same. */
static void rv_setcc(struct VEmit *e, int cond, int d, int a, int b)
{
    switch (cond)
    {
    case VC_EQ:
    case VC_NE:
        if (b == X_ZERO)
            b = a, a = X_ZERO;
        if (a != X_ZERO)
        {
            put_insn(e, rv_xor(d, a, b));
            b = d;
        }
        put_insn(e, cond == VC_EQ ? rv_sltiu(d, b, 1) : rv_sltu(d, X_ZERO, b));
        break;
    case VC_LTU: put_insn(e, rv_sltu(d, a, b)); break;
    case VC_GTU: put_insn(e, rv_sltu(d, b, a)); break;
    case VC_GEU: put_insn(e, rv_sltu(d, a, b)); put_insn(e, rv_xori(d, d, 1)); break;
    case VC_LEU: put_insn(e, rv_sltu(d, b, a)); put_insn(e, rv_xori(d, d, 1)); break;
    case VC_LT:  put_insn(e, rv_slt(d, a, b)); break;
    case VC_GT:  put_insn(e, rv_slt(d, b, a)); break;
    case VC_GE:  put_insn(e, rv_slt(d, a, b)); put_insn(e, rv_xori(d, d, 1)); break;
    default:     put_insn(e, rv_slt(d, b, a)); put_insn(e, rv_xori(d, d, 1)); break;
    }
}

static void v_setcc(struct VEmit *e, int cond, int rd, int ra, int rb)
{
    rv_setcc(e, cond, X(rd), X(ra), X(rb));
}

static void v_setcc64(struct VEmit *e, int cond, int rd, int ra, int rb)
{
    rv_setcc(e, cond, X(rd), X(ra), X(rb));
}

static void v_clz(struct VEmit *e, int rd, int rs)
{
    put_insn(e, rv_clzw(X(rd), X(rs)));
}

static void v_insert(struct VEmit *e, int rd, int rs, int size)
{
    int d = X(rd), s = X(rs);

    if (size == 4)
    {
        if (d != s)
            put_insn(e, rv_addiw(d, s, 0));
        return;
    }
    if (d == s)
        return;
    if (s != X_ZERO)
        put_insn(e, size == 1 ? rv_andi(R_T1, s, 255) : rv_zext_h(R_T1, s));
    if (size == 1)
        put_insn(e, rv_andi(d, d, -256));
    else
    {
        put_insn(e, rv_srli(d, d, 16));
        put_insn(e, rv_slli(d, d, 16));
    }
    if (s != X_ZERO)
        put_insn(e, rv_or(d, d, R_T1));
}

static void v_ld_state(struct VEmit *e, int rd, unsigned off)
{
    put_insn(e, rv_load(2, X(rd), R_STATE, (int32_t)off));
}

static void v_st_state(struct VEmit *e, int rs, unsigned off)
{
    put_insn(e, rv_store(2, X(rs), R_STATE, (int32_t)off));
}

static void v_ext64(struct VEmit *e, int is_signed, int rd, int rs)
{
    if (is_signed)
        put_insn(e, rv_addiw(X(rd), X(rs), 0));
    else
        put_insn(e, rv_add_uw(X(rd), X(rs), X_ZERO));
}

static void v_alu64(struct VEmit *e, int op, int rd, int ra, int rb)
{
    int d = X(rd), a = X(ra), b = X(rb);

    switch (op)
    {
    case V_ADD: put_insn(e, rv_add(d, a, b)); break;
    case V_SUB: put_insn(e, rv_sub(d, a, b)); break;
    case V_AND: put_insn(e, rv_and(d, a, b)); break;
    case V_OR:  put_insn(e, rv_or(d, a, b)); break;
    case V_XOR: put_insn(e, rv_xor(d, a, b)); break;
    case V_ANDN: put_insn(e, rv_andn(d, a, b)); break;
    case V_SHL: put_insn(e, rv_sll(d, a, b)); break;
    case V_SHR: put_insn(e, rv_srl(d, a, b)); break;
    case V_SAR: put_insn(e, rv_sra(d, a, b)); break;
    case V_MUL: put_insn(e, rv_mul(d, a, b)); break;
    case V_DIVS: put_insn(e, rv_div(d, a, b)); break;
    case V_DIVU: put_insn(e, rv_divu(d, a, b)); break;
    case V_REMS: put_insn(e, rv_rem(d, a, b)); break;
    case V_REMU: put_insn(e, rv_remu(d, a, b)); break;
    default: e->bad = 1; break;
    }
}

static void v_alui64(struct VEmit *e, int op, int rd, int ra, uint32_t imm)
{
    int d = X(rd), a = X(ra);

    switch (op)
    {
    case V_SHL: put_insn(e, rv_slli(d, a, (int)imm)); break;
    case V_SHR: put_insn(e, rv_srli(d, a, (int)imm)); break;
    case V_SAR: put_insn(e, rv_srai(d, a, (int)imm)); break;
    case V_AND: put_insn(e, rv_andi(d, a, (int32_t)imm)); break;
    case V_OR:  put_insn(e, rv_ori(d, a, (int32_t)imm)); break;
    default: e->bad = 1; break;
    }
}

static void v_trunc(struct VEmit *e, int rd, int rs)
{
    put_insn(e, rv_addiw(X(rd), X(rs), 0));
}

/* ------------------------------------------------------------------
   Branches
   ------------------------------------------------------------------ */

static unsigned v_pos(const struct VEmit *e)
{
    return e->n;
}

static int32_t rel_to(const struct VEmit *e, uintptr_t target)
{
    return (int32_t)((intptr_t)target - (intptr_t)(e->origin + e->n));
}

/* A branch of cond on a, b (registers) at the current position, its offset
   still 0. Far: the inverse branch over a jal, which reaches 1 MiB. */
static VFix rv_branch(struct VEmit *e, int cond, int a, int b, int far)
{
    int f3, swap = 0;
    VFix at;

    switch (cond)
    {
    case VC_EQ: f3 = BR_EQ; break;
    case VC_NE: f3 = BR_NE; break;
    case VC_LTU: f3 = BR_LTU; break;
    case VC_GEU: f3 = BR_GEU; break;
    case VC_GTU: f3 = BR_LTU; swap = 1; break;
    case VC_LEU: f3 = BR_GEU; swap = 1; break;
    case VC_LT: f3 = BR_LT; break;
    case VC_GE: f3 = BR_GE; break;
    case VC_GT: f3 = BR_LT; swap = 1; break;
    default: f3 = BR_GE; swap = 1; break;
    }
    if (swap)
    {
        int s = a;

        a = b;
        b = s;
    }
    if (far)
    {
        put_insn(e, rv_b(8, b, a, f3 ^ 1));
        at = e->n;
        put_insn(e, rv_j(0, X_ZERO));
        return at;
    }
    at = e->n;
    put_insn(e, rv_b(0, b, a, f3));
    return at;
}

static VFix v_br(struct VEmit *e, int cond, int ra, int rb, int far)
{
    return rv_branch(e, cond, X(ra), X(rb), far);
}

static VFix v_br64(struct VEmit *e, int cond, int ra, int rb, int far)
{
    return rv_branch(e, cond, X(ra), X(rb), far);
}

static VFix v_bri(struct VEmit *e, int cond, int ra, int32_t imm, int far)
{
    if (imm == 0)
        return rv_branch(e, cond, X(ra), X_ZERO, far);
    rv_li(e, R_T1, (uint32_t)imm);
    return rv_branch(e, cond, X(ra), R_T1, far);
}

static VFix v_jmp(struct VEmit *e, int far)
{
    VFix at = e->n;

    (void)far;
    put_insn(e, rv_j(0, X_ZERO));
    return at;
}

static void v_patch(struct VEmit *e, VFix fix, unsigned to)
{
    int32_t off = (int32_t)to - (int32_t)fix;
    uint32_t w;

    if (fix == V_NO_FIX)
        return;
    if (fix + 4 > e->cap || to > e->cap)
    {
        e->bad = 1;
        return;
    }
    w = get32(e, fix);
    if ((w & 0x7Fu) == OPC_JAL)
    {
        if (off < -(1 << 20) || off >= (1 << 20))
            e->bad = 1;
        w = rv_j(off, (int)(w >> 7 & 31));
    }
    else
    {
        if (off < -4096 || off >= 4096)
            e->bad = 1;
        w = rv_b(off, (int)(w >> 20 & 31), (int)(w >> 15 & 31), (int)(w >> 12 & 7));
    }
    set32(e, fix, w);
}

/* auipc + jalr to an address anywhere within 2 GiB */
static void rv_far_jump(struct VEmit *e, int link, int tmp, uintptr_t target)
{
    int32_t off = rel_to(e, target), lo = (int32_t)((uint32_t)off << 20) >> 20;

    put_insn(e, rv_u(((uint32_t)off - (uint32_t)lo) >> 12, tmp, OPC_AUIPC));
    put_insn(e, rv_jalr(link, tmp, lo));
}

static void v_jmp_glue(struct VEmit *e, uintptr_t glue)
{
    rv_far_jump(e, X_ZERO, R_T1, glue);
}

/* The slow-path glue returns through s7 (V_SCR), which an access may
   change. */
static void v_call_glue(struct VEmit *e, uintptr_t glue)
{
    rv_far_jump(e, R_SCR, R_SCR, glue);
}

static void v_budget_loop(struct VEmit *e, unsigned to)
{
    int32_t off;

    put_insn(e, rv_load(2, R_T1, R_STATE, ST_WORK));
    put_insn(e, rv_addiw(R_T1, R_T1, -1));
    put_insn(e, rv_store(2, R_T1, R_STATE, ST_WORK));
    off = (int32_t)to - (int32_t)e->n;
    if (off >= -4096)
        put_insn(e, rv_b(off, X_ZERO, R_T1, BR_NE));
    else
    {
        put_insn(e, rv_b(8, X_ZERO, R_T1, BR_EQ));
        off = (int32_t)to - (int32_t)e->n;
        if (off < -(1 << 20))
            e->bad = 1;
        put_insn(e, rv_j(off, X_ZERO));
    }
}

/* ------------------------------------------------------------------
   Guest accesses
   ------------------------------------------------------------------ */

static unsigned v_access_fast(struct VEmit *e, int op, int bytes, int areg, VFix fix[3])
{
    int r = X(areg), val = X(V_VAL);
    unsigned n = 0;

    fix[n++] = rv_branch(e, VC_GEU, r, R_LIMIT, 1);
    if (bytes > 1)
    {
        /* a word or long that ends in the next page */
        put_insn(e, rv_addi(R_SCR, r, bytes - 1));
        put_insn(e, rv_xor(R_SCR, R_SCR, r));
        put_insn(e, rv_srli(R_SCR, R_SCR, M68KJIT_PAGE_SHIFT));
        fix[n++] = rv_branch(e, VC_NE, R_SCR, X_ZERO, 1);
    }
    put_insn(e, rv_srliw(R_SCR, r, M68KJIT_PAGE_SHIFT));
    put_insn(e, rv_add(R_SCR, R_SCR, R_STATE));
    put_insn(e, rv_load(4, R_SCR, R_SCR, ST_PAGES));
    put_insn(e, rv_andi(R_SCR, R_SCR, op == V_STORE ? M68KJIT_PAGE_WRITE_HOST : M68KJIT_PAGE_READ_HOST));
    fix[n++] = rv_branch(e, VC_NE, R_SCR, X_ZERO, 1);
    if (op == V_PROBE)
        return n;
    /* guest memory a byte at a time: big-endian, and at any alignment */
    put_insn(e, rv_add_uw(R_SCR, r, R_MEM));
    if (op == V_LOAD)
    {
        put_insn(e, rv_load(4, val, R_SCR, 0));
        if (bytes >= 2)
        {
            int i;

            for (i = 1; i < bytes; i++)
            {
                put_insn(e, rv_load(4, R_T1, R_SCR, i));
                put_insn(e, i == 3 ? rv_slliw(val, val, 8) : rv_slli(val, val, 8));
                put_insn(e, rv_or(val, val, R_T1));
            }
        }
        return n;
    }
    if (bytes == 1)
        put_insn(e, rv_store(0, val, R_SCR, 0));
    else
    {
        int i;

        for (i = 0; i < bytes - 1; i++)
        {
            put_insn(e, rv_srli(R_T1, val, 8 * (bytes - 1 - i)));
            put_insn(e, rv_store(0, R_T1, R_SCR, i));
        }
        put_insn(e, rv_store(0, val, R_SCR, bytes - 1));
    }
    return n;
}

/* The far page branch ends with a jal at page. Read the bitmap
   bytewise too: the two-byte window can start at an odd address. */
static void v_store_probe(struct VEmit *e, int bytes, int areg, VFix page)
{
    int r = X(areg), tmp = X(V_F2);
    VFix slow;

    put_insn(e, rv_load(3, R_SCR, R_STATE, ST_MARKS));
    put_insn(e, rv_srliw(R_T1, r, M68KJIT_PAGE_SHIFT));
    put_insn(e, rv_slli(R_T1, R_T1, 2));
    put_insn(e, rv_add(R_SCR, R_SCR, R_T1));
    put_insn(e, rv_load(2, R_SCR, R_SCR, 0));  /* signed offset */
    slow = rv_branch(e, VC_LE, R_SCR, X_ZERO, 0);
    put_insn(e, rv_load(3, R_T1, R_STATE, ST_SAVED));
    put_insn(e, rv_add(R_SCR, R_SCR, R_T1));
    put_insn(e, rv_srliw(R_T1, r, 4));
    put_insn(e, rv_andi(R_T1, R_T1, 255));
    put_insn(e, rv_add(R_SCR, R_SCR, R_T1));
    put_insn(e, rv_load(4, tmp, R_SCR, 0));
    if (bytes > 1)
    {
        put_insn(e, rv_load(4, R_SCR, R_SCR, 1));
        put_insn(e, rv_slli(R_SCR, R_SCR, 8));
        put_insn(e, rv_or(tmp, tmp, R_SCR));
    }
    put_insn(e, rv_srliw(R_T1, r, 1));
    put_insn(e, rv_andi(R_T1, R_T1, 7));
    put_insn(e, rv_srl(tmp, tmp, R_T1));
    if (bytes == 1)
        put_insn(e, rv_andi(tmp, tmp, 1));
    else
    {
        put_insn(e, rv_andi(R_T1, r, 1));
        put_insn(e, rv_slli(R_T1, R_T1, (bytes == 2) ? 1 : 2));
        put_insn(e, rv_ori(R_T1, R_T1, bytes - 1));
        put_insn(e, rv_and(tmp, tmp, R_T1));
    }
    v_patch(e, rv_branch(e, VC_EQ, tmp, X_ZERO, 1), page + 4);
    v_patch(e, slow, v_pos(e));
}

#include "m68kjit_vemit.c"

/* ------------------------------------------------------------------
   Glue
   ------------------------------------------------------------------ */

#define FRAME 112       /* ra and s0-s11, 16-byte aligned */

/* The guest registers to (store) or from the state. */
static void glue_regs(struct VEmit *e, int load)
{
    int i;

    for (i = 0; i < 16; i++)
        put_insn(e, load ? rv_load(2, X(i), R_STATE, 4 * i) : rv_store(2, X(i), R_STATE, 4 * i));
}

static void emit_glue(struct HJGlue *g, struct VEmit *e)
{
    unsigned i;
    uintptr_t common;
    VFix to_abort, to_budget;
    int32_t off;

    /* enter(state, entry) */
    g->enter = e->origin + e->n;
    put_insn(e, rv_addi(X_SP, X_SP, -FRAME));
    put_insn(e, rv_store(3, X_RA, X_SP, 0));
    put_insn(e, rv_store(3, 8, X_SP, 8));
    put_insn(e, rv_store(3, 9, X_SP, 16));
    for (i = 0; i < 10; i++)
        put_insn(e, rv_store(3, 18 + (int)i, X_SP, 24 + 8 * (int)i));
    put_insn(e, rv_addi(R_STATE, 10, 0));
    put_insn(e, rv_addi(R_SCR, 11, 0));
    put_insn(e, rv_load(3, R_MEM, R_STATE, ST_MEM));
    put_insn(e, rv_load(2, R_FLAGS, R_STATE, ST_FLAGS));
    put_insn(e, rv_load(2, R_LIMIT, R_STATE, ST_LIMIT));
    put_insn(e, rv_load(2, R_T1, R_STATE, ST_BUDGET));
    put_insn(e, rv_store(2, R_T1, R_STATE, ST_WORK));
    glue_regs(e, 1);
    put_insn(e, rv_jalr(X_ZERO, R_SCR, 0));

    /* exit: s4 = next PC, s5 = reason */
    g->exit = e->origin + e->n;
    put_insn(e, rv_store(2, X(V_ADDR), R_STATE, ST_PC));
    glue_regs(e, 0);
    put_insn(e, rv_store(2, R_FLAGS, R_STATE, ST_FLAGS));
    put_insn(e, rv_addi(10, X(V_VAL), 0));
    put_insn(e, rv_load(3, X_RA, X_SP, 0));
    put_insn(e, rv_load(3, 8, X_SP, 8));
    put_insn(e, rv_load(3, 9, X_SP, 16));
    for (i = 0; i < 10; i++)
        put_insn(e, rv_load(3, 18 + (int)i, X_SP, 24 + 8 * (int)i));
    put_insn(e, rv_addi(X_SP, X_SP, FRAME));
    put_insn(e, RV_RET);

    g->budget = e->origin + e->n;
    rv_li(e, X(V_VAL), HJ_EXIT_BUDGET);
    off = (int32_t)(g->exit - (e->origin + e->n));
    put_insn(e, rv_j(off, X_ZERO));

    /* lookup: s4 = guest PC. The block ended at an address it does not
       continue at by itself: back to the run loop, which finds or
       translates the block there. With a slice budget of 1
       (mj_tr_cpu_create) every block ends its slice here or at its back
       edge, so the run loop sees each block and counts its instructions. */
    g->lookup = e->origin + e->n;
    put_insn(e, rv_load(2, R_T1, R_STATE, ST_WORK));
    put_insn(e, rv_addiw(R_T1, R_T1, -1));
    put_insn(e, rv_store(2, R_T1, R_STATE, ST_WORK));
    to_budget = e->n;
    put_insn(e, rv_b(0, X_ZERO, R_T1, BR_EQ));
    rv_li(e, X(V_VAL), HJ_EXIT_LOOKUP);
    off = (int32_t)(g->exit - (e->origin + e->n));
    put_insn(e, rv_j(off, X_ZERO));
    v_patch(e, to_budget, (unsigned)(g->budget - e->origin));

    /* slow access: s4 address (kept), s5 value, s11 kind, s9 guest PC; the
       return address in s7 */
    common = e->origin + e->n;
    glue_regs(e, 0);
    put_insn(e, rv_addi(10, R_STATE, 0));
    put_insn(e, rv_addiw(11, X(V_ADDR), 0));
    put_insn(e, rv_addiw(12, X(V_VAL), 0));
    put_insn(e, rv_addiw(13, R_T1, 0));
    put_insn(e, rv_addiw(14, X(V_F2), 0));
    put_insn(e, rv_load(3, 5, R_STATE, ST_SLOW));
    put_insn(e, rv_jalr(X_RA, 5, 0));
    put_insn(e, rv_addiw(X(V_VAL), 10, 0));
    glue_regs(e, 1);
    put_insn(e, rv_load(2, R_LIMIT, R_STATE, ST_LIMIT));
    put_insn(e, rv_load(2, R_T1, R_STATE, ST_ABORT));
    to_abort = e->n;
    put_insn(e, rv_b(0, X_ZERO, R_T1, BR_NE));
    put_insn(e, rv_jalr(X_ZERO, R_SCR, 0));
    v_patch(e, to_abort, e->n);
    put_insn(e, rv_addi(X(V_ADDR), X(V_F2), 0));   /* the PC of the access the host stopped */
    rv_li(e, X(V_VAL), HJ_EXIT_ABORT);
    off = (int32_t)(g->exit - (e->origin + e->n));
    put_insn(e, rv_j(off, X_ZERO));
    for (i = 0; i < SLOW_KINDS; i++)
    {
        g->slow[i] = e->origin + e->n;
        rv_li(e, R_T1, i);
        off = (int32_t)(common - (e->origin + e->n));
        put_insn(e, rv_j(off, X_ZERO));
    }
}

/* ------------------------------------------------------------------
   The interface with the core (m68kjit_backend.h)
   ------------------------------------------------------------------ */

int hjb_runs(void)
{
    return HJ_RUNS;
}

size_t hjb_glue(void *trans, uint8_t *buf, size_t cap, uintptr_t origin, struct HJGlue *g)
{
    struct VEmit e;

    (void)trans;
    memset(&e, 0, sizeof(e));
    e.buf = buf;
    e.cap = (unsigned)cap;
    e.origin = origin;
    emit_glue(g, &e);
    return e.bad ? 0 : e.n;
}

/* The core runs a block after code memory was published; this hart may
   have fetched its old contents. */
void hjb_sync(void)
{
#if HJ_RUNS
    /* RVA22U64 leaves Zifencei out; AROS runs in S-mode, where it is there */
    __asm__ __volatile__(".option push\n.option arch, +zifencei\nfence.i\n.option pop" ::: "memory");
#endif
}

#ifdef M68KJIT_TEST_SEAMS
/* For the host checks. Words that GNU as 2.44 (riscv64-linux-gnu, -march=
   rv64gc_zba_zbb) assembled from the same text. */
int hjb_encoder_self_test(char *message, unsigned long size)
{
    const struct { uint32_t want, got; const char *text; } enc[] =
    {
        { 0x00c58533u, rv_add(10, 11, 12), "add a0,a1,a2" },
        { 0x40c58533u, rv_sub(10, 11, 12), "sub a0,a1,a2" },
        { 0x00c5953bu, rv_sllw(10, 11, 12), "sllw a0,a1,a2" },
        { 0x40c5d53bu, rv_sraw(10, 11, 12), "sraw a0,a1,a2" },
        { 0x02c5c533u, rv_div(10, 11, 12), "div a0,a1,a2" },
        { 0x02c5f533u, rv_remu(10, 11, 12), "remu a0,a1,a2" },
        { 0x02c5853bu, rv_mulw(10, 11, 12), "mulw a0,a1,a2" },
        { 0x40c5f533u, rv_andn(10, 11, 12), "andn a0,a1,a2" },
        { 0x60c5d53bu, rv_rorw(10, 11, 12), "rorw a0,a1,a2" },
        { 0x0805853bu, rv_add_uw(10, 11, 0), "zext.w a0,a1" },
        { 0x0805c53bu, rv_zext_h(10, 11), "zext.h a0,a1" },
        { 0x80058513u, rv_addi(10, 11, -2048), "addi a0,a1,-2048" },
        { 0x7ff5851bu, rv_addiw(10, 11, 2047), "addiw a0,a1,2047" },
        { 0xf005f513u, rv_andi(10, 11, -256), "andi a0,a1,-256" },
        { 0x0015b513u, rv_sltiu(10, 11, 1), "seqz a0,a1" },
        { 0x01f5d51bu, rv_srliw(10, 11, 31), "srliw a0,a1,31" },
        { 0x4045d51bu, rv_sraiw(10, 11, 4), "sraiw a0,a1,4" },
        { 0x6105d51bu, rv_roriw(10, 11, 16), "roriw a0,a1,16" },
        { 0x6005951bu, rv_clzw(10, 11), "clzw a0,a1" },
        { 0x60459513u, rv_sext_b(10, 11), "sext.b a0,a1" },
        { 0x60559513u, rv_sext_h(10, 11), "sext.h a0,a1" },
        { 0x02059513u, rv_slli(10, 11, 32), "slli a0,a1,32" },
        { 0x4205d513u, rv_srai(10, 11, 32), "srai a0,a1,32" },
        { 0x0805c503u, rv_load(4, 10, 11, 128), "lbu a0,128(a1)" },
        { 0x04c42503u, rv_load(2, 10, 8, ST_ABORT), "lw a0,76(s0)" },
        { 0x06043283u, rv_load(3, 5, 8, ST_SLOW), "ld t0,96(s0)" },
        { 0x06a42823u, rv_store(2, 10, 8, 112), "sw a0,112(s0)" },
        { 0xfea43c23u, rv_store(3, 10, 8, -8), "sd a0,-8(s0)" },
        { 0x00a580a3u, rv_store(0, 10, 11, 1), "sb a0,1(a1)" },
        { 0x00b51463u, rv_b(8, 11, 10, BR_NE), "bne a0,a1,.+8" },
        { 0xfeb57ee3u, rv_b(-4, 11, 10, BR_GEU), "bgeu a0,a1,.-4" },
        { 0x7eb56fe3u, rv_b(4094, 11, 10, BR_LTU), "bltu a0,a1,.+4094" },
        { 0x80b50063u, rv_b(-4096, 11, 10, BR_EQ), "beq a0,a1,.-4096" },
        { 0x0080006fu, rv_j(8, 0), "j .+8" },
        { 0x800000efu, rv_j(-1048576, 1), "jal ra,.-1048576" },
        { 0x7ffffd6fu, rv_j(1048574, 26), "jal s10,.+1048574" },
        { 0x00012bb7u, rv_u(0x12, 23, OPC_LUI), "lui s7,0x12" },
        { 0xfffffd97u, rv_u(0xFFFFF, 27, OPC_AUIPC), "auipc s11,0xfffff" },
        { 0x7f8d8be7u, rv_jalr(23, 27, 2040), "jalr s7,2040(s11)" },
        { 0x000b8067u, rv_jalr(0, 23, 0), "jr s7" },
    };
    unsigned i, bad = 0;

    for (i = 0; i < sizeof(enc) / sizeof(enc[0]); i++)
        if (enc[i].want != enc[i].got && bad++ == 0 && message)
            snprintf(message, size, "%s: %08lx, want %08lx", enc[i].text,
                     (unsigned long)enc[i].got, (unsigned long)enc[i].want);
    if (!bad && message)
        snprintf(message, size, "%u encodings", i);
    return (int)bad;
}
#endif
