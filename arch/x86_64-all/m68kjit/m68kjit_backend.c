/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the code generator for x86_64 (m68kjit_backend.h).
    It implements the operations of the portable code generator
    (workbench/libs/m68kjit/m68kjit_vemit.h) in x86-64 code of the base
    instruction set, and its glue.

    x86-64 has 16 registers, too few to keep the 68k ones: D0-D7 and A0-A7
    stay in the state, and translated code uses them as memory operands.
    32-bit values in registers are zero-extended, as the 32-bit
    instructions leave them.
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef M68KJIT_TEST_SEAMS
#include <stdio.h>              /* the encoder self test of the host checks */
#endif
#include "m68kjit_vemit.h"
#include "m68kjit_platform.h"

/* translated code runs on x86_64, where the platform can run it */
#if defined(__x86_64__) && M68KJIT_PLAT_RUNS
#define HJ_RUNS 1
#else
#define HJ_RUNS 0
#endif

const char hjb_engine_name[] = "m68kjit 1.0 (x86_64 translator)";

/* ------------------------------------------------------------------
   Host registers
   ------------------------------------------------------------------ */

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };

/* rbx holds the state, rbp guest memory and r12 the flags. The
   temporaries a slow access keeps are in callee-saved registers (r13-r15),
   or the slow-path glue saves them (r8, and r9 for its own use); rax, rcx,
   rdx and r11 are the code generator's own, for the operations x86 binds
   to them and for moves between memory operands. */
#define R_STATE RBX
#define R_MEM   RBP
#define R_FLAGS R12
#define X_MEM   (-1)    /* a 68k register: in the state */
#define X_NONE  (-2)    /* V_ZERO */

static const int8_t vreg_x[V_NREGS] =
{
    X_MEM, X_MEM, X_MEM, X_MEM, X_MEM, X_MEM, X_MEM, X_MEM,
    X_MEM, X_MEM, X_MEM, X_MEM, X_MEM, X_MEM, X_MEM, X_MEM,
    R13,        /* V_ADDR */
    RSI,        /* V_VAL */
    R14,        /* V_SRC */
    RDI,        /* V_SCR */
    R8,         /* V_F1 */
    R9,         /* V_F2 */
    R15,        /* V_RES */
    R10,        /* V_T1 */
    R_FLAGS,    /* V_FLAGS */
    X_NONE      /* V_ZERO */
};

#define X(v) ((int)vreg_x[(v)])

/* ------------------------------------------------------------------
   x86-64 encodings
   ------------------------------------------------------------------ */

/* An operand of the r/m field: a register, or memory at base + index +
   disp (index < 0 for none). */
struct XRM
{
    int reg;                /* >= 0: a register operand */
    int base, index;
    int32_t disp;
};

static struct XRM xr(int reg) { struct XRM m = { reg, 0, -1, 0 }; return m; }
static struct XRM xm(int base, int32_t disp) { struct XRM m = { -1, base, -1, disp }; return m; }
static struct XRM xmi(int base, int index, int32_t disp) { struct XRM m = { -1, base, index, disp }; return m; }

static int fits8(int32_t v) { return v >= -128 && v <= 127; }

/* Prefixes (0x66 for 16 bits), REX, opcode bytes, ModRM, SIB and
   displacement. w: REX.W; byte: an 8-bit register operand, which needs
   REX for spl-dil. */
static void x_insn(struct VEmit *e, int p66, int w, int byte, const uint8_t *op, int oplen, int reg,
                   const struct XRM *rm)
{
    uint8_t rex = 0x40 | (w ? 8 : 0) | (reg >= 8 ? 4 : 0);
    int i, mod, rmf;

    if (rm->reg >= 0)
        rex |= rm->reg >= 8 ? 1 : 0;
    else
        rex |= (rm->base >= 8 ? 1 : 0) | (rm->index >= 8 ? 2 : 0);
    if (p66)
        put8(e, 0x66);
    if (rex != 0x40 || (byte && ((reg >= 4 && reg < 8) || (rm->reg >= 4 && rm->reg < 8))))
        put8(e, rex);
    for (i = 0; i < oplen; i++)
        put8(e, op[i]);
    if (rm->reg >= 0)
    {
        put8(e, (uint8_t)(0xC0 | (reg & 7) << 3 | (rm->reg & 7)));
        return;
    }
    if (rm->disp == 0 && (rm->base & 7) != RBP)
        mod = 0;
    else if (fits8(rm->disp))
        mod = 1;
    else
        mod = 2;
    rmf = rm->index >= 0 || (rm->base & 7) == RSP ? 4 : (rm->base & 7);
    put8(e, (uint8_t)(mod << 6 | (reg & 7) << 3 | rmf));
    if (rmf == 4)
        put8(e, (uint8_t)((rm->index >= 0 ? (rm->index & 7) : 4) << 3 | (rm->base & 7)));
    if (mod == 1)
        put8(e, (uint8_t)rm->disp);
    else if (mod == 2)
        put32(e, (uint32_t)rm->disp);
}

static void x_op1(struct VEmit *e, int w, uint8_t op, int reg, struct XRM rm)
{
    x_insn(e, 0, w, 0, &op, 1, reg, &rm);
}

static void x_op2(struct VEmit *e, int w, uint8_t op0, uint8_t op1, int reg, struct XRM rm)
{
    const uint8_t op[2] = { op0, op1 };

    x_insn(e, 0, w, 0, op, 2, reg, &rm);
}

/* ALU group: 0 ADD, 1 OR, 4 AND, 5 SUB, 6 XOR, 7 CMP */
enum { XA_ADD = 0, XA_OR = 1, XA_AND = 4, XA_SUB = 5, XA_XOR = 6, XA_CMP = 7 };

static void x_alu_rm_r(struct VEmit *e, int w, int grp, struct XRM dst, int src)  /* dst op= src */
{
    x_op1(e, w, (uint8_t)(grp << 3 | 1), src, dst);
}

static void x_alu_r_rm(struct VEmit *e, int w, int grp, int dst, struct XRM src)  /* dst op= src */
{
    x_op1(e, w, (uint8_t)(grp << 3 | 3), dst, src);
}

static void x_alu_rm_i(struct VEmit *e, int w, int grp, struct XRM dst, int32_t imm)
{
    if (fits8(imm))
    {
        x_op1(e, w, 0x83, grp, dst);
        put8(e, (uint8_t)imm);
    }
    else
    {
        x_op1(e, w, 0x81, grp, dst);
        put32(e, (uint32_t)imm);
    }
}

static void x_mov_rm_r(struct VEmit *e, int w, struct XRM dst, int src) { x_op1(e, w, 0x89, src, dst); }
static void x_mov_r_rm(struct VEmit *e, int w, int dst, struct XRM src) { x_op1(e, w, 0x8B, dst, src); }

static void x_mov_r_i(struct VEmit *e, int dst, uint32_t imm)       /* mov r32, imm32 */
{
    if (dst >= 8)
        put8(e, 0x41);
    put8(e, (uint8_t)(0xB8 + (dst & 7)));
    put32(e, imm);
}

static void x_mov_rm_i(struct VEmit *e, struct XRM dst, uint32_t imm)   /* mov r/m32, imm32 */
{
    x_op1(e, 0, 0xC7, 0, dst);
    put32(e, imm);
}

/* shift group: 0 ROL, 1 ROR, 4 SHL, 5 SHR, 7 SAR */
enum { XS_ROL = 0, XS_ROR = 1, XS_SHL = 4, XS_SHR = 5, XS_SAR = 7 };

static void x_shift_i(struct VEmit *e, int w, int grp, struct XRM dst, int n)
{
    x_op1(e, w, 0xC1, grp, dst);
    put8(e, (uint8_t)n);
}

static void x_shift_cl(struct VEmit *e, int w, int grp, struct XRM dst)
{
    x_op1(e, w, 0xD3, grp, dst);
}

static void x_push(struct VEmit *e, int r)
{
    if (r >= 8)
        put8(e, 0x41);
    put8(e, (uint8_t)(0x50 + (r & 7)));
}

static void x_pop(struct VEmit *e, int r)
{
    if (r >= 8)
        put8(e, 0x41);
    put8(e, (uint8_t)(0x58 + (r & 7)));
}

/* condition codes */
enum { CC_B = 2, CC_AE = 3, CC_E = 4, CC_NE = 5, CC_BE = 6, CC_A = 7, CC_L = 12, CC_GE = 13,
       CC_LE = 14, CC_G = 15 };

static int x_cc(int cond)
{
    static const uint8_t cc[] = { CC_E, CC_NE, CC_B, CC_AE, CC_A, CC_BE, CC_L, CC_GE, CC_G, CC_LE };

    return cc[cond];
}

/* ------------------------------------------------------------------
   Operands of virtual registers
   ------------------------------------------------------------------ */

/* The r/m operand of a virtual register that is not V_ZERO. */
static struct XRM vrm(int v)
{
    return X(v) == X_MEM ? xm(R_STATE, 4 * v) : xr(X(v));
}

static int is_reg(int v) { return X(v) >= 0; }

/* A register with the 32-bit value of v: its own, or 'tmp' loaded. */
static int v_in(struct VEmit *e, int v, int tmp)
{
    if (is_reg(v))
        return X(v);
    if (X(v) == X_NONE)
        x_alu_rm_r(e, 0, XA_XOR, xr(tmp), tmp);
    else
        x_mov_r_rm(e, 0, tmp, vrm(v));
    return tmp;
}

/* rd = host register r (32 bits) */
static void v_out(struct VEmit *e, int rd, int r)
{
    if (!is_reg(rd))
        x_mov_rm_r(e, 0, vrm(rd), r);
    else if (X(rd) != r)
        x_mov_rm_r(e, 0, xr(X(rd)), r);
}

/* host register tmp = the 32-bit value of v */
static void x_load(struct VEmit *e, int tmp, int v)
{
    if (X(v) == X_NONE)
        x_alu_rm_r(e, 0, XA_XOR, xr(tmp), tmp);
    else if (!(is_reg(v) && X(v) == tmp))
        x_mov_r_rm(e, 0, tmp, vrm(v));
}

/* ------------------------------------------------------------------
   Data operations
   ------------------------------------------------------------------ */

static void v_movi(struct VEmit *e, int rd, uint32_t imm)
{
    if (is_reg(rd))
    {
        if (imm == 0)
            x_alu_rm_r(e, 0, XA_XOR, xr(X(rd)), X(rd));
        else
            x_mov_r_i(e, X(rd), imm);
    }
    else
        x_mov_rm_i(e, vrm(rd), imm);
}

static void v_mov(struct VEmit *e, int rd, int rs)
{
    if (rd == rs)
        return;
    if (X(rs) == X_NONE)
    {
        v_movi(e, rd, 0);
        return;
    }
    if (is_reg(rd))
    {
        x_mov_r_rm(e, 0, X(rd), vrm(rs));
        return;
    }
    v_out(e, rd, v_in(e, rs, RAX));
}

/* dst op= src, 32 bits, for the ALU group: src a register, memory or 0 */
static void x_alu_v(struct VEmit *e, int grp, int dst, int rs)
{
    if (X(rs) == X_NONE)
        x_alu_rm_i(e, 0, grp, xr(dst), 0);
    else
        x_alu_r_rm(e, 0, grp, dst, vrm(rs));
}

static void v_alu(struct VEmit *e, int op, int rd, int ra, int rb)
{
    int grp = -1, comm = 0, d;

    switch (op)
    {
    case V_ADD: grp = XA_ADD; comm = 1; break;
    case V_SUB: grp = XA_SUB; break;
    case V_AND: grp = XA_AND; comm = 1; break;
    case V_OR:  grp = XA_OR; comm = 1; break;
    case V_XOR: grp = XA_XOR; comm = 1; break;
    case V_MUL: comm = 1; break;
    default: break;
    }
    if (grp >= 0 && !is_reg(rd) && X(rd) != X_NONE && rd == ra)
    {
        /* a 68k register in place: op [state + n], src */
        if (X(rb) == X_NONE)
            x_alu_rm_i(e, 0, grp, vrm(rd), 0);
        else
            x_alu_rm_r(e, 0, grp, vrm(rd), is_reg(rb) ? X(rb) : (x_load(e, RAX, rb), RAX));
        return;
    }
    if (grp >= 0 || op == V_MUL)
    {
        /* d = ra; d op= rb; rd = d */
        if (is_reg(rd) && rd == ra)
            d = X(rd);
        else if (is_reg(rd) && rd != rb)
        {
            d = X(rd);
            x_load(e, d, ra);
        }
        else if (is_reg(rd) && comm)
        {
            rb = ra;                /* rd holds the other operand already */
            d = X(rd);
        }
        else
        {
            d = RAX;
            x_load(e, RAX, ra);
        }
        if (op == V_MUL)
        {
            if (X(rb) == X_NONE)
                x_alu_rm_r(e, 0, XA_XOR, xr(d), d);
            else
                x_op2(e, 0, 0x0F, 0xAF, d, vrm(rb));
        }
        else
            x_alu_v(e, grp, d, rb);
        v_out(e, rd, d);
        return;
    }
    if (op == V_ANDN)
    {
        x_load(e, RAX, rb);
        x_op1(e, 0, 0xF7, 2, xr(RAX));                  /* not eax */
        x_alu_v(e, XA_AND, RAX, ra);
        v_out(e, rd, RAX);
        return;
    }
    /* shifts and the rotate by rb mod 32: the count in cl */
    x_load(e, RCX, rb);
    x_load(e, RAX, ra);
    x_shift_cl(e, 0, op == V_SHL ? XS_SHL : op == V_SHR ? XS_SHR : op == V_SAR ? XS_SAR : XS_ROR, xr(RAX));
    v_out(e, rd, RAX);
}

static void v_alui(struct VEmit *e, int op, int rd, int ra, uint32_t imm)
{
    struct XRM d;
    int grp = -1;

    switch (op)
    {
    case V_ADD: grp = XA_ADD; break;
    case V_SUB: grp = XA_SUB; break;
    case V_AND: grp = XA_AND; break;
    case V_ANDN: grp = XA_AND; imm = ~imm; break;
    case V_OR:  grp = XA_OR; break;
    case V_XOR: grp = XA_XOR; break;
    default: break;
    }
    if (op == V_MUL)
    {
        int r = v_in(e, ra, RAX);

        x_op1(e, 0, 0x69, RAX, xr(r));                  /* imul eax, r, imm32 */
        put32(e, imm);
        v_out(e, rd, RAX);
        return;
    }
    /* d: rd itself when ra is already there, or a register first */
    if (rd == ra && X(rd) != X_NONE)
        d = vrm(rd);
    else if (is_reg(rd))
    {
        v_mov(e, rd, ra);
        d = xr(X(rd));
    }
    else
    {
        x_load(e, RAX, ra);
        d = xr(RAX);
    }
    if (grp >= 0)
        x_alu_rm_i(e, 0, grp, d, (int32_t)imm);
    else
        x_shift_i(e, 0, op == V_SHL ? XS_SHL : op == V_SHR ? XS_SHR : op == V_SAR ? XS_SAR : XS_ROR, d,
                  (int)(imm & 31));
    if (d.reg == RAX)
        v_out(e, rd, RAX);
}

static void v_ext(struct VEmit *e, int kind, int rd, int rs)
{
    int d = is_reg(rd) ? X(rd) : RAX;
    uint8_t op = kind == V_SX8 ? 0xBE : kind == V_SX16 ? 0xBF : kind == V_ZX8 ? 0xB6 : 0xB7;
    const uint8_t ops[2] = { 0x0F, op };
    struct XRM s;

    if (X(rs) == X_NONE)
    {
        v_movi(e, rd, 0);
        return;
    }
    s = vrm(rs);
    x_insn(e, 0, 0, kind == V_SX8 || kind == V_ZX8, ops, 2, d, &s);
    v_out(e, rd, d);
}

/* cmp a, b of 32 or 64 bits, a and b virtual registers */
static void x_cmp(struct VEmit *e, int w, int ra, int rb)
{
    if (X(rb) == X_NONE)
    {
        if (X(ra) == X_NONE)
            x_alu_rm_r(e, 0, XA_XOR, xr(RAX), RAX);    /* sets ZF, clears CF */
        else
            x_alu_rm_i(e, w, XA_CMP, vrm(ra), 0);
        return;
    }
    if (X(ra) == X_NONE)
    {
        x_load(e, RAX, ra);
        x_alu_r_rm(e, w, XA_CMP, RAX, vrm(rb));
    }
    else if (is_reg(ra))
        x_alu_r_rm(e, w, XA_CMP, X(ra), vrm(rb));
    else if (is_reg(rb))
        x_alu_rm_r(e, w, XA_CMP, vrm(ra), X(rb));
    else
        x_alu_r_rm(e, w, XA_CMP, v_in(e, ra, RAX), vrm(rb));
}

static void x_setcc(struct VEmit *e, int cond, int w, int rd, int ra, int rb)
{
    x_cmp(e, w, ra, rb);
    x_op2(e, 0, 0x0F, (uint8_t)(0x90 + x_cc(cond)), 0, xr(RAX));      /* setcc al */
    x_op2(e, 0, 0x0F, 0xB6, RAX, xr(RAX));                            /* movzx eax, al */
    v_out(e, rd, RAX);
}

static void v_setcc(struct VEmit *e, int cond, int rd, int ra, int rb)
{
    x_setcc(e, cond, 0, rd, ra, rb);
}

static void v_setcc64(struct VEmit *e, int cond, int rd, int ra, int rb)
{
    x_setcc(e, cond, 1, rd, ra, rb);
}

/* clz = bsr ^ 31; for 0, 63 ^ 31 = 32 */
static void v_clz(struct VEmit *e, int rd, int rs)
{
    x_mov_r_i(e, RCX, 63);
    x_op2(e, 0, 0x0F, 0xBD, RAX, vrm(rs));          /* bsr eax, rs */
    x_op2(e, 0, 0x0F, 0x44, RAX, xr(RCX));          /* cmovz eax, ecx */
    x_alu_rm_i(e, 0, XA_XOR, xr(RAX), 31);
    v_out(e, rd, RAX);
}

static void v_insert(struct VEmit *e, int rd, int rs, int size)
{
    int s;
    struct XRM d;

    if (size == 4)
    {
        v_mov(e, rd, rs);
        return;
    }
    if (rd == rs)
        return;
    s = v_in(e, rs, RAX);
    d = vrm(rd);
    if (size == 1)
    {
        const uint8_t op = 0x88;

        x_insn(e, 0, 0, 1, &op, 1, s, &d);              /* mov r/m8, r8 */
    }
    else
    {
        const uint8_t op = 0x89;

        x_insn(e, 1, 0, 0, &op, 1, s, &d);              /* mov r/m16, r16 */
    }
}

static void v_ld_state(struct VEmit *e, int rd, unsigned off)
{
    int d = is_reg(rd) ? X(rd) : RAX;

    x_mov_r_rm(e, 0, d, xm(R_STATE, (int32_t)off));
    v_out(e, rd, d);
}

static void v_st_state(struct VEmit *e, int rs, unsigned off)
{
    x_mov_rm_r(e, 0, xm(R_STATE, (int32_t)off), v_in(e, rs, RAX));
}

static void v_ext64(struct VEmit *e, int is_signed, int rd, int rs)
{
    int d = X(rd);

    if (d < 0)
    {
        e->bad = 1;
        return;
    }
    if (X(rs) == X_NONE)
        x_alu_rm_r(e, 0, XA_XOR, xr(d), d);
    else if (is_signed)
        x_op1(e, 1, 0x63, d, vrm(rs));                  /* movsxd */
    else
        x_mov_r_rm(e, 0, d, vrm(rs));                   /* mov r32: zero-extends */
}

static void v_alu64(struct VEmit *e, int op, int rd, int ra, int rb)
{
    int d = X(rd), a = X(ra), b = X(rb), grp = -1;

    if (d < 0 || a < 0 || (b < 0 && b != X_NONE))
    {
        e->bad = 1;
        return;
    }
    switch (op)
    {
    case V_ADD: grp = XA_ADD; break;
    case V_SUB: grp = XA_SUB; break;
    case V_AND: grp = XA_AND; break;
    case V_OR:  grp = XA_OR; break;
    case V_XOR: grp = XA_XOR; break;
    default: break;
    }
    if (b == X_NONE)
    {
        x_alu_rm_r(e, 0, XA_XOR, xr(RCX), RCX);
        b = RCX;
    }
    if (grp >= 0 || op == V_MUL || op == V_ANDN)
    {
        x_mov_r_rm(e, 1, RAX, xr(a));
        if (op == V_MUL)
            x_op2(e, 1, 0x0F, 0xAF, RAX, xr(b));
        else if (op == V_ANDN)
        {
            x_mov_r_rm(e, 1, RCX, xr(b));
            x_op1(e, 1, 0xF7, 2, xr(RCX));
            x_alu_r_rm(e, 1, XA_AND, RAX, xr(RCX));
        }
        else
            x_alu_r_rm(e, 1, grp, RAX, xr(b));
        x_mov_r_rm(e, 1, d, xr(RAX));
        return;
    }
    if (op == V_SHL || op == V_SHR || op == V_SAR)
    {
        x_mov_r_rm(e, 1, RCX, xr(b));
        x_mov_r_rm(e, 1, RAX, xr(a));
        x_shift_cl(e, 1, op == V_SHL ? XS_SHL : op == V_SHR ? XS_SHR : XS_SAR, xr(RAX));
        x_mov_r_rm(e, 1, d, xr(RAX));
        return;
    }
    /* divisions: rdx:rax by b; the divisor is never 0. idiv traps on
       INT64_MIN / -1, whose quotient overflows: by -1 the quotient is the
       negated dividend and the remainder 0, as the other processors give. */
    {
        int is_signed = op == V_DIVS || op == V_REMS, rem = op == V_REMS || op == V_REMU;
        unsigned minus1 = 0, done = 0;

        x_mov_r_rm(e, 1, RAX, xr(a));
        if (is_signed)
        {
            x_alu_rm_i(e, 1, XA_CMP, xr(b), -1);
            put8(e, 0x0F); put8(e, 0x80 + CC_E);
            minus1 = e->n;
            put32(e, 0);
            put8(e, 0x48); put8(e, 0x99);               /* cqo */
            x_op1(e, 1, 0xF7, 7, xr(b));                /* idiv */
        }
        else
        {
            x_alu_rm_r(e, 0, XA_XOR, xr(RDX), RDX);
            x_op1(e, 1, 0xF7, 6, xr(b));                /* div */
        }
        x_mov_r_rm(e, 1, d, xr(rem ? RDX : RAX));
        if (is_signed)
        {
            put8(e, 0xE9);
            done = e->n;
            put32(e, 0);
            set32(e, minus1, e->n - (minus1 + 4));
            if (rem)
                x_alu_rm_r(e, 0, XA_XOR, xr(d), d);
            else
            {
                x_op1(e, 1, 0xF7, 3, xr(RAX));          /* neg rax */
                x_mov_r_rm(e, 1, d, xr(RAX));
            }
            set32(e, done, e->n - (done + 4));
        }
    }
}

static void v_alui64(struct VEmit *e, int op, int rd, int ra, uint32_t imm)
{
    int d = X(rd), a = X(ra);

    if (d < 0 || a < 0)
    {
        e->bad = 1;
        return;
    }
    if (d != a)
        x_mov_r_rm(e, 1, d, xr(a));
    switch (op)
    {
    case V_SHL: x_shift_i(e, 1, XS_SHL, xr(d), (int)(imm & 63)); break;
    case V_SHR: x_shift_i(e, 1, XS_SHR, xr(d), (int)(imm & 63)); break;
    case V_SAR: x_shift_i(e, 1, XS_SAR, xr(d), (int)(imm & 63)); break;
    case V_AND: x_alu_rm_i(e, 1, XA_AND, xr(d), (int32_t)imm); break;
    case V_OR:  x_alu_rm_i(e, 1, XA_OR, xr(d), (int32_t)imm); break;
    default: e->bad = 1; break;
    }
}

static void v_trunc(struct VEmit *e, int rd, int rs)
{
    if (is_reg(rd))
        x_mov_r_rm(e, 0, X(rd), xr(X(rs)));
    else
        x_mov_rm_r(e, 0, vrm(rd), X(rs));
}

/* ------------------------------------------------------------------
   Branches: rel32 everywhere; a fix is the offset of its rel32 field.
   ------------------------------------------------------------------ */

static unsigned v_pos(const struct VEmit *e)
{
    return e->n;
}

static VFix x_jcc(struct VEmit *e, int cc)
{
    VFix at;

    put8(e, 0x0F);
    put8(e, (uint8_t)(0x80 + cc));
    at = e->n;
    put32(e, 0);
    return at;
}

static VFix v_br(struct VEmit *e, int cond, int ra, int rb, int far)
{
    (void)far;
    x_cmp(e, 0, ra, rb);
    return x_jcc(e, x_cc(cond));
}

static VFix v_br64(struct VEmit *e, int cond, int ra, int rb, int far)
{
    (void)far;
    x_cmp(e, 1, ra, rb);
    return x_jcc(e, x_cc(cond));
}

static VFix v_bri(struct VEmit *e, int cond, int ra, int32_t imm, int far)
{
    (void)far;
    if (X(ra) == X_NONE)
    {
        x_load(e, RAX, ra);
        x_alu_rm_i(e, 0, XA_CMP, xr(RAX), imm);
    }
    else
        x_alu_rm_i(e, 0, XA_CMP, vrm(ra), imm);
    return x_jcc(e, x_cc(cond));
}

static VFix v_jmp(struct VEmit *e, int far)
{
    VFix at;

    (void)far;
    put8(e, 0xE9);
    at = e->n;
    put32(e, 0);
    return at;
}

static void v_patch(struct VEmit *e, VFix fix, unsigned to)
{
    if (fix == V_NO_FIX)
        return;
    set32(e, fix, (uint32_t)((int32_t)to - (int32_t)(fix + 4)));
}

static void x_rel32(struct VEmit *e, uint8_t op, uintptr_t target)
{
    put8(e, op);
    put32(e, (uint32_t)(int32_t)((intptr_t)target - (intptr_t)(e->origin + e->n + 4)));
}

static void v_jmp_glue(struct VEmit *e, uintptr_t glue)
{
    x_rel32(e, 0xE9, glue);
}

static void v_call_glue(struct VEmit *e, uintptr_t glue)
{
    x_rel32(e, 0xE8, glue);
}

static void v_budget_loop(struct VEmit *e, unsigned to)
{
    x_op1(e, 0, 0xFF, 1, xm(R_STATE, ST_WORK));         /* dec dword [state + ST_WORK] */
    v_patch(e, x_jcc(e, CC_NE), to);
}

/* ------------------------------------------------------------------
   Guest accesses
   ------------------------------------------------------------------ */

static unsigned v_access_fast(struct VEmit *e, int op, int bytes, int areg, VFix fix[3])
{
    int r = v_in(e, areg, RDX), val = X(V_VAL);
    struct XRM g = xmi(R_MEM, r, 0);
    unsigned n = 0;

    x_alu_r_rm(e, 0, XA_CMP, r, xm(R_STATE, ST_LIMIT));
    fix[n++] = x_jcc(e, CC_AE);
    if (bytes > 1)
    {
        /* a word or long that ends in the next page */
        x_mov_r_rm(e, 0, RCX, xr(r));
        x_alu_rm_i(e, 0, XA_AND, xr(RCX), 0xFFF);
        x_alu_rm_i(e, 0, XA_CMP, xr(RCX), 0x1000 - bytes);
        fix[n++] = x_jcc(e, CC_A);
    }
    x_mov_r_rm(e, 0, RCX, xr(r));
    x_shift_i(e, 0, XS_SHR, xr(RCX), M68KJIT_PAGE_SHIFT);
    {
        struct XRM p = xmi(R_STATE, RCX, ST_PAGES);

        x_op1(e, 0, 0xF6, 0, p);                        /* test byte [state + rcx + ST_PAGES], mask */
        put8(e, op == V_STORE ? M68KJIT_PAGE_WRITE_HOST : M68KJIT_PAGE_READ_HOST);
    }
    fix[n++] = x_jcc(e, CC_NE);
    if (op == V_PROBE)
        return n;
    if (op == V_LOAD)
    {
        if (bytes == 1)
            x_op2(e, 0, 0x0F, 0xB6, val, g);            /* movzx */
        else if (bytes == 2)
        {
            const uint8_t rol[1] = { 0xC1 };
            struct XRM v = xr(val);

            x_op2(e, 0, 0x0F, 0xB7, val, g);            /* movzx */
            x_insn(e, 1, 0, 0, rol, 1, XS_ROL, &v);     /* rol r16, 8 */
            put8(e, 8);
        }
        else
        {
            x_mov_r_rm(e, 0, val, g);
            if (val >= 8)
                put8(e, 0x41);
            put8(e, 0x0F);
            put8(e, (uint8_t)(0xC8 + (val & 7)));       /* bswap */
        }
        return n;
    }
    if (bytes == 1)
    {
        const uint8_t mov8 = 0x88;

        x_insn(e, 0, 0, 1, &mov8, 1, val, &g);
    }
    else if (bytes == 2)
    {
        const uint8_t rol[1] = { 0xC1 }, mov = 0x89;
        struct XRM a = xr(RAX);

        x_mov_r_rm(e, 0, RAX, xr(val));
        x_insn(e, 1, 0, 0, rol, 1, XS_ROL, &a);
        put8(e, 8);
        x_insn(e, 1, 0, 0, &mov, 1, RAX, &g);
    }
    else
    {
        x_mov_r_rm(e, 0, RAX, xr(val));
        put8(e, 0x0F);
        put8(e, 0xC8);                                  /* bswap eax */
        x_mov_rm_r(e, 0, g, RAX);
    }
    return n;
}

/* The page branch leaves the page in ecx and the address in r (edx
   for an address register in the state). Its rel32 ends at page + 4. */
static void v_store_probe(struct VEmit *e, int bytes, int areg, VFix page)
{
    int r = (is_reg(areg)) ? X(areg) : RDX;
    VFix slow;

    x_mov_r_rm(e, 1, RAX, xm(R_STATE, ST_MARKS));
    x_shift_i(e, 0, XS_SHL, xr(RCX), 2);
    x_mov_r_rm(e, 0, RAX, xmi(RAX, RCX, 0));
    x_alu_rm_i(e, 0, XA_CMP, xr(RAX), 0);
    slow = x_jcc(e, CC_LE);
    x_alu_r_rm(e, 1, XA_ADD, RAX, xm(R_STATE, ST_SAVED));
    x_mov_r_rm(e, 0, R11, xr(r));
    x_shift_i(e, 0, XS_SHR, xr(R11), 4);
    x_alu_rm_i(e, 0, XA_AND, xr(R11), 255);
    x_op2(e, 0, 0x0F, 0xB7, RAX, xmi(RAX, R11, 0));  /* movzx two bitmap bytes */
    x_mov_r_rm(e, 0, RCX, xr(r));
    x_alu_rm_i(e, 0, XA_AND, xr(RCX), 15);
    x_shift_i(e, 0, XS_SHR, xr(RCX), 1);
    x_shift_cl(e, 0, XS_SHR, xr(RAX));
    if (bytes == 1)
        x_alu_rm_i(e, 0, XA_AND, xr(RAX), 1);
    else
    {
        x_mov_r_rm(e, 0, R11, xr(r));
        x_alu_rm_i(e, 0, XA_AND, xr(R11), 1);
        x_shift_i(e, 0, XS_SHL, xr(R11), (bytes == 2) ? 1 : 2);
        x_alu_rm_i(e, 0, XA_OR, xr(R11), bytes - 1);
        x_alu_rm_r(e, 0, XA_AND, xr(RAX), R11);
    }
    v_patch(e, x_jcc(e, CC_E), page + 4);
    v_patch(e, slow, v_pos(e));
}

#include "m68kjit_vemit.c"

/* ------------------------------------------------------------------
   Glue
   ------------------------------------------------------------------ */

static const int saved[6] = { RBX, RBP, R12, R13, R14, R15 };

static void emit_glue(struct HJGlue *g, struct VEmit *e)
{
    unsigned i, to_abort, to_budget;
    uintptr_t common;
    int k;

    /* enter(state, entry): rdi, rsi. The stack is 16-byte aligned inside
       translated code, and 8 off it in the slow-path glue's frame. */
    g->enter = e->origin + e->n;
    for (k = 0; k < 6; k++)
        x_push(e, saved[k]);
    x_alu_rm_i(e, 1, XA_SUB, xr(RSP), 8);
    x_mov_r_rm(e, 1, R_STATE, xr(RDI));
    x_mov_r_rm(e, 1, R_MEM, xm(R_STATE, ST_MEM));
    x_mov_r_rm(e, 0, R_FLAGS, xm(R_STATE, ST_FLAGS));
    x_mov_r_rm(e, 0, RAX, xm(R_STATE, ST_BUDGET));
    x_mov_rm_r(e, 0, xm(R_STATE, ST_WORK), RAX);
    x_op1(e, 0, 0xFF, 4, xr(RSI));                      /* jmp rsi */

    /* exit: r13d = next PC, esi = reason */
    g->exit = e->origin + e->n;
    x_mov_rm_r(e, 0, xm(R_STATE, ST_PC), X(V_ADDR));
    x_mov_rm_r(e, 0, xm(R_STATE, ST_FLAGS), R_FLAGS);
    x_mov_r_rm(e, 0, RAX, xr(X(V_VAL)));
    x_alu_rm_i(e, 1, XA_ADD, xr(RSP), 8);
    for (k = 5; k >= 0; k--)
        x_pop(e, saved[k]);
    put8(e, 0xC3);

    g->budget = e->origin + e->n;
    x_mov_r_i(e, X(V_VAL), HJ_EXIT_BUDGET);
    x_rel32(e, 0xE9, g->exit);

    /* lookup: r13d = guest PC. The block ended at an address it does not
       continue at by itself: back to the run loop, which finds or
       translates the block there. With a slice budget of 1
       (mj_tr_cpu_create) every block ends its slice here or at its back
       edge, so the run loop sees each block and counts its instructions. */
    g->lookup = e->origin + e->n;
    x_op1(e, 0, 0xFF, 1, xm(R_STATE, ST_WORK));         /* dec */
    to_budget = x_jcc(e, CC_E);
    set32(e, to_budget, (uint32_t)(int32_t)((intptr_t)g->budget - (intptr_t)(e->origin + to_budget + 4)));
    x_mov_r_i(e, X(V_VAL), HJ_EXIT_LOOKUP);
    x_rel32(e, 0xE9, g->exit);

    /* slow access: r13d address (kept), esi value, r10d kind, r9d guest
       PC; called from translated code. r8 (V_F1) and r9 are kept. */
    common = e->origin + e->n;
    x_push(e, R8);
    x_push(e, R9);
    x_alu_rm_i(e, 1, XA_SUB, xr(RSP), 8);
    x_mov_r_rm(e, 0, RDX, xr(RSI));
    x_mov_r_rm(e, 0, RSI, xr(X(V_ADDR)));
    x_mov_r_rm(e, 0, RCX, xr(X(V_T1)));
    x_mov_r_rm(e, 0, R8, xr(R9));
    x_mov_r_rm(e, 1, RDI, xr(R_STATE));
    x_op1(e, 0, 0xFF, 2, xm(R_STATE, ST_SLOW));         /* call [state + ST_SLOW] */
    x_mov_r_rm(e, 0, X(V_VAL), xr(RAX));
    x_alu_rm_i(e, 1, XA_ADD, xr(RSP), 8);
    x_pop(e, R9);
    x_pop(e, R8);
    x_alu_rm_i(e, 0, XA_CMP, xm(R_STATE, ST_ABORT), 0);
    to_abort = x_jcc(e, CC_NE);
    put8(e, 0xC3);
    v_patch(e, to_abort, e->n);
    x_alu_rm_i(e, 1, XA_ADD, xr(RSP), 8);               /* the return into the block */
    x_mov_r_rm(e, 0, X(V_ADDR), xr(R9));                /* the PC of the access the host stopped */
    x_mov_r_i(e, X(V_VAL), HJ_EXIT_ABORT);
    x_rel32(e, 0xE9, g->exit);
    for (i = 0; i < SLOW_KINDS; i++)
    {
        g->slow[i] = e->origin + e->n;
        x_mov_r_i(e, X(V_T1), i);
        x_rel32(e, 0xE9, common);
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

/* x86 keeps instruction fetch coherent with stores on the processor that
   made them; m68kjit_plat_code_write_end() covers the others. */
void hjb_sync(void)
{
}

#ifdef M68KJIT_TEST_SEAMS
/* For the host checks: the bytes of instructions the encoder makes, and
   the bytes GNU as 2.44 (x86_64-linux-gnu) assembled from the same text. */
static unsigned st_emit(uint8_t *buf, int which)
{
    struct VEmit e;

    memset(&e, 0, sizeof(e));
    e.buf = buf;
    e.cap = 16;
    switch (which)
    {
    case 0: x_mov_r_rm(&e, 0, RSI, xm(RBX, 28)); break;
    case 1: x_mov_rm_r(&e, 0, xm(RBX, 60), R13); break;
    case 2: x_alu_rm_i(&e, 0, XA_AND, xr(R12), -2); break;
    case 3: x_alu_rm_i(&e, 0, XA_ADD, xm(RBX, 4), 0x12345); break;
    case 4: x_op2(&e, 0, 0x0F, 0xB6, RSI, xmi(RBP, R13, 0)); break;
    case 5: x_op1(&e, 0, 0xF6, 0, xmi(RBX, RCX, ST_PAGES)); put8(&e, 2); break;
    case 6: { const uint8_t op = 0x88; struct XRM m = xmi(RBP, RDX, 0); x_insn(&e, 0, 0, 1, &op, 1, RSI, &m); } break;
    case 7: { const uint8_t op = 0x89; struct XRM m = xm(RBX, 8); x_insn(&e, 1, 0, 0, &op, 1, RAX, &m); } break;
    case 8: x_op1(&e, 1, 0x63, R15, xm(RBX, 12)); break;
    case 9: x_op1(&e, 1, 0xF7, 7, xr(R9)); break;
    case 10: x_shift_cl(&e, 0, XS_ROR, xr(RAX)); break;
    case 11: x_shift_i(&e, 1, XS_SHR, xr(RDI), 32); break;
    case 12: x_op2(&e, 0, 0x0F, 0x94, 0, xr(RAX)); break;
    case 13: x_mov_r_i(&e, R10, 7); break;
    case 14: x_op1(&e, 0, 0xFF, 2, xm(RBX, ST_SLOW)); break;
    case 15: x_push(&e, R15); x_pop(&e, RBX); break;
    case 16: x_alu_rm_r(&e, 1, XA_CMP, xr(R8), R9); break;
    case 17: x_op1(&e, 0, 0xFF, 1, xm(RBX, ST_WORK)); break;
    default: return 0;
    }
    return e.n;
}

int hjb_encoder_self_test(char *message, unsigned long size)
{
    static const struct { const char *want, *text; } enc[] =
    {
        { "8b731c", "mov esi,[rbx+28]" },
        { "44896b3c", "mov [rbx+60],r13d" },
        { "4183e4fe", "and r12d,-2" },
        { "81430445230100", "add dword [rbx+4],0x12345" },
        { "420fb6742d00", "movzx esi,byte [rbp+r13]" },
        { "f6840b9000000002", "test byte [rbx+rcx+144],2" },
        { "4088741500", "mov [rbp+rdx],sil" },
        { "66894308", "mov [rbx+8],ax" },
        { "4c637b0c", "movsxd r15,dword [rbx+12]" },
        { "49f7f9", "idiv r9" },
        { "d3c8", "ror eax,cl" },
        { "48c1ef20", "shr rdi,32" },
        { "0f94c0", "sete al" },
        { "41ba07000000", "mov r10d,7" },
        { "ff5360", "call qword [rbx+96]" },
        { "41575b", "push r15; pop rbx" },
        { "4d39c8", "cmp r8,r9" },
        { "ff4b70", "dec dword [rbx+112]" },
    };
    unsigned i, bad = 0;

    for (i = 0; i < sizeof(enc) / sizeof(enc[0]); i++)
    {
        uint8_t buf[16];
        char hex[40];
        unsigned n = st_emit(buf, (int)i), j;

        for (j = 0; j < n && 2 * j + 2 < sizeof(hex); j++)
            snprintf(hex + 2 * j, 3, "%02x", buf[j]);
        hex[2 * j] = 0;
        if (strcmp(hex, enc[i].want) && bad++ == 0 && message)
            snprintf(message, size, "%s: %s, want %s", enc[i].text, hex, enc[i].want);
    }
    if (!bad && message)
        snprintf(message, size, "%u encodings", i);
    return (int)bad;
}
#endif
