/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the code generator for AArch64 (m68kjit_backend.h).
    It emits AArch64 code for the 68k instructions the core decodes: guest
    memory through the host's map, an exit to the host wherever the host
    has to act.
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef M68KJIT_TEST_SEAMS
#include <stdio.h>              /* the encoder self test of the host checks */
#endif
#include "m68kjit_backend.h"
#include "m68kjit_platform.h"

/* translated code runs on AArch64, where the platform can run it */
#if defined(__aarch64__) && M68KJIT_PLAT_RUNS
#define HJ_RUNS 1
#else
#define HJ_RUNS 0
#endif

const char hjb_engine_name[] = "m68kjit 1.0 (AArch64 translator)";

/* ------------------------------------------------------------------
   A64 encodings. Register 31 is SP or ZR as each form defines it.
   ------------------------------------------------------------------ */

enum { A64_EQ, A64_NE, A64_HS, A64_LO, A64_MI, A64_PL, A64_VS, A64_VC,
       A64_HI, A64_LS, A64_GE, A64_LT, A64_GT, A64_LE, A64_AL };

#define ZR 31
#define SP 31

static uint32_t a64_addsub_imm(int sf, int sub, int s, int rd, int rn, uint32_t imm12, int lsl12)
{
    return (uint32_t)sf << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | 0x11000000u |
           (uint32_t)lsl12 << 22 | (imm12 & 0xFFFu) << 10 | (uint32_t)rn << 5 | (uint32_t)rd;
}

/* shift: 0 LSL, 1 LSR, 2 ASR */
static uint32_t a64_addsub_reg(int sf, int sub, int s, int rd, int rn, int rm, int shift, int amount)
{
    return (uint32_t)sf << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | 0x0B000000u |
           (uint32_t)shift << 22 | (uint32_t)rm << 16 | (uint32_t)(amount & 63) << 10 |
           (uint32_t)rn << 5 | (uint32_t)rd;
}

/* opc: 0 AND, 1 ORR, 2 EOR, 3 ANDS; invert: BIC, ORN, EON, BICS */
static uint32_t a64_logic_reg(int sf, int opc, int invert, int rd, int rn, int rm, int shift, int amount)
{
    return (uint32_t)sf << 31 | (uint32_t)opc << 29 | 0x0A000000u | (uint32_t)shift << 22 |
           (uint32_t)invert << 21 | (uint32_t)rm << 16 | (uint32_t)(amount & 63) << 10 |
           (uint32_t)rn << 5 | (uint32_t)rd;
}

/* N:immr:imms of a bitmask immediate, or -1 if the value has none. */
static int a64_bitmask(uint64_t value, int sf, uint32_t *field)
{
    unsigned size = 64, ones, r;
    uint64_t emask, elem, run;

    if (!sf)
    {
        value &= 0xFFFFFFFFu;
        value |= value << 32;
    }
    if (value == 0 || value == ~(uint64_t)0)
        return -1;
    while (size > 2)
    {
        unsigned half = size / 2;
        uint64_t mask = ((uint64_t)1 << half) - 1;

        if ((value & mask) != ((value >> half) & mask))
            break;
        size = half;
    }
    emask = size == 64 ? ~(uint64_t)0 : ((uint64_t)1 << size) - 1;
    elem = value & emask;
    ones = 0;
    for (r = 0; r < size; r++)
        ones += (unsigned)((elem >> r) & 1);
    run = ((uint64_t)1 << ones) - 1;
    for (r = 0; r < size; r++)
    {
        uint64_t rot = r ? ((elem >> r) | (elem << (size - r))) & emask : elem;

        if (rot == run)
        {
            uint32_t immr = (size - r) % size;
            uint32_t imms = ((~(size - 1) << 1) & 0x3Fu) | (ones - 1);

            *field = (uint32_t)(size == 64) << 12 | immr << 6 | imms;
            return 0;
        }
    }
    return -1;
}

static uint32_t a64_logic_imm(int sf, int opc, int rd, int rn, uint32_t field)
{
    return (uint32_t)sf << 31 | (uint32_t)opc << 29 | 0x12000000u | field << 10 |
           (uint32_t)rn << 5 | (uint32_t)rd;
}

/* opc: 0 MOVN, 2 MOVZ, 3 MOVK */
static uint32_t a64_movw(int sf, int opc, int rd, uint32_t imm16, int hw)
{
    return (uint32_t)sf << 31 | (uint32_t)opc << 29 | 0x12800000u | (uint32_t)hw << 21 |
           (imm16 & 0xFFFFu) << 5 | (uint32_t)rd;
}

/* opc: 0 SBFM, 1 BFM, 2 UBFM */
static uint32_t a64_bitfield(int sf, int opc, int rd, int rn, int immr, int imms)
{
    return (uint32_t)sf << 31 | (uint32_t)opc << 29 | 0x13000000u | (uint32_t)sf << 22 |
           (uint32_t)(immr & 63) << 16 | (uint32_t)(imms & 63) << 10 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_extr(int sf, int rd, int rn, int rm, int lsb)
{
    return (uint32_t)sf << 31 | 0x13800000u | (uint32_t)sf << 22 | (uint32_t)rm << 16 |
           (uint32_t)(lsb & 63) << 10 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_rev32(int rd, int rn) { return 0x5AC00800u | (uint32_t)rn << 5 | (uint32_t)rd; }
static uint32_t a64_rev16(int rd, int rn) { return 0x5AC00400u | (uint32_t)rn << 5 | (uint32_t)rd; }
static uint32_t a64_clz(int rd, int rn) { return 0x5AC01000u | (uint32_t)rn << 5 | (uint32_t)rd; }

static uint32_t a64_csel(int sf, int rd, int rn, int rm, int cond)
{
    return (uint32_t)sf << 31 | 0x1A800000u | (uint32_t)rm << 16 | (uint32_t)cond << 12 |
           (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_csinc(int sf, int rd, int rn, int rm, int cond)
{
    return (uint32_t)sf << 31 | 0x1A800400u | (uint32_t)rm << 16 | (uint32_t)cond << 12 |
           (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_adc_sbc(int sf, int sub, int s, int rd, int rn, int rm)
{
    return (uint32_t)sf << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | 0x1A000000u |
           (uint32_t)rm << 16 | (uint32_t)rn << 5 | (uint32_t)rd;
}

/* op: 0 LSLV, 1 LSRV, 2 ASRV, 3 RORV */
static uint32_t a64_shiftv(int sf, int op, int rd, int rn, int rm)
{
    return (uint32_t)sf << 31 | 0x1AC02000u | (uint32_t)rm << 16 |
           (uint32_t)(op & 3) << 10 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_lslv(int rd, int rn, int rm) { return a64_shiftv(0, 0, rd, rn, rm); }

static uint32_t a64_div(int sf, int is_signed, int rd, int rn, int rm)
{
    return (uint32_t)sf << 31 | 0x1AC00800u | (uint32_t)rm << 16 |
           (uint32_t)(is_signed ? 1 : 0) << 10 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_mul(int rd, int rn, int rm)
{
    return 0x1B007C00u | (uint32_t)rm << 16 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_msub(int sf, int rd, int rn, int rm, int ra)
{
    return (uint32_t)sf << 31 | 0x1B008000u | (uint32_t)rm << 16 |
           (uint32_t)ra << 10 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_smull(int rd, int rn, int rm)
{
    return 0x9B207C00u | (uint32_t)rm << 16 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_umull(int rd, int rn, int rm)
{
    return 0x9BA07C00u | (uint32_t)rm << 16 | (uint32_t)rn << 5 | (uint32_t)rd;
}

static uint32_t a64_mrs_nzcv(int rt) { return 0xD53B4200u | (uint32_t)rt; }

/* size: 0 byte, 1 halfword, 2 word; address [Xn, Wm, UXTW] */
static uint32_t a64_ldst_reg(int size, int load, int rt, int rn, int rm)
{
    return (uint32_t)size << 30 | 0x38200800u | (uint32_t)load << 22 | (uint32_t)rm << 16 |
           2u << 13 | (uint32_t)rn << 5 | (uint32_t)rt;
}

/* size: 0 byte to 3 doubleword; unsigned scaled offset in bytes */
static uint32_t a64_ldst_uimm(int size, int load, int rt, int rn, uint32_t offset)
{
    return (uint32_t)size << 30 | 0x39000000u | (uint32_t)load << 22 |
           ((offset >> size) & 0xFFFu) << 10 | (uint32_t)rn << 5 | (uint32_t)rt;
}

/* mode: 1 post-index, 2 signed offset, 3 pre-index */
static uint32_t a64_ldstp(int x64, int load, int mode, int rt, int rt2, int rn, int offset)
{
    int scale = x64 ? 3 : 2;

    return (uint32_t)(x64 ? 2 : 0) << 30 | 0x28000000u | (uint32_t)mode << 23 |
           (uint32_t)load << 22 | (uint32_t)((offset >> scale) & 0x7F) << 15 |
           (uint32_t)rt2 << 10 | (uint32_t)rn << 5 | (uint32_t)rt;
}

static uint32_t a64_b(int32_t words) { return 0x14000000u | ((uint32_t)words & 0x03FFFFFFu); }
static uint32_t a64_bl(int32_t words) { return 0x94000000u | ((uint32_t)words & 0x03FFFFFFu); }
static uint32_t a64_bcond(int cond, int32_t words)
{
    return 0x54000000u | (((uint32_t)words & 0x7FFFFu) << 5) | (uint32_t)cond;
}
static uint32_t a64_cbz(int sf, int nz, int rt, int32_t words)
{
    return (uint32_t)sf << 31 | 0x34000000u | (uint32_t)nz << 24 |
           (((uint32_t)words & 0x7FFFFu) << 5) | (uint32_t)rt;
}
static uint32_t a64_tbz(int nz, int rt, int bit, int32_t words)
{
    return (uint32_t)(bit >> 5) << 31 | 0x36000000u | (uint32_t)nz << 24 |
           (uint32_t)(bit & 31) << 19 | (((uint32_t)words & 0x3FFFu) << 5) | (uint32_t)rt;
}
static uint32_t a64_br(int rn) { return 0xD61F0000u | (uint32_t)rn << 5; }
static uint32_t a64_blr(int rn) { return 0xD63F0000u | (uint32_t)rn << 5; }
#define A64_RET 0xD65F03C0u

/* Aliases, 32-bit unless the name says otherwise. */
static uint32_t a64_mov(int rd, int rm) { return a64_logic_reg(0, 1, 0, rd, ZR, rm, 0, 0); }
static uint32_t a64_mov64(int rd, int rm) { return a64_logic_reg(1, 1, 0, rd, ZR, rm, 0, 0); }
static uint32_t a64_cmp(int rn, int rm) { return a64_addsub_reg(0, 1, 1, ZR, rn, rm, 0, 0); }
static uint32_t a64_tst(int rn, int rm) { return a64_logic_reg(0, 3, 0, ZR, rn, rm, 0, 0); }
static uint32_t a64_lsl(int rd, int rn, int s) { return a64_bitfield(0, 2, rd, rn, (32 - s) & 31, 31 - s); }
static uint32_t a64_lsr(int rd, int rn, int s) { return a64_bitfield(0, 2, rd, rn, s, 31); }
static uint32_t a64_asr(int rd, int rn, int s) { return a64_bitfield(0, 0, rd, rn, s, 31); }
static uint32_t a64_ubfx(int rd, int rn, int lsb, int width) { return a64_bitfield(0, 2, rd, rn, lsb, lsb + width - 1); }
static uint32_t a64_bfi(int rd, int rn, int lsb, int width) { return a64_bitfield(0, 1, rd, rn, (32 - lsb) & 31, width - 1); }
static uint32_t a64_sxtb(int rd, int rn) { return a64_bitfield(0, 0, rd, rn, 0, 7); }
static uint32_t a64_sxth(int rd, int rn) { return a64_bitfield(0, 0, rd, rn, 0, 15); }
static uint32_t a64_uxtb(int rd, int rn) { return a64_bitfield(0, 2, rd, rn, 0, 7); }
static uint32_t a64_uxth(int rd, int rn) { return a64_bitfield(0, 2, rd, rn, 0, 15); }
static uint32_t a64_ror(int rd, int rn, int s) { return a64_extr(0, rd, rn, rn, s); }
static uint32_t a64_cset(int rd, int cond) { return a64_csinc(0, rd, ZR, ZR, cond ^ 1); }

/* Logical immediates the translator uses, all encodable. */
static uint32_t a64_logic_const(int opc, int rd, int rn, uint32_t value)
{
    uint32_t field = 0;

    if (a64_bitmask(value, 0, &field) != 0)
        m68kjit_plat_dead_end();
    return a64_logic_imm(0, opc, rd, rn, field);
}

/* ------------------------------------------------------------------
   Code emission
   ------------------------------------------------------------------ */

struct HJEmit
{
    uint32_t *buf;
    unsigned n, cap;
    uintptr_t origin;   /* host address of buf[0] once copied */
    int bad;            /* too long, or a branch out of range */
};

static void put(struct HJEmit *e, uint32_t word)
{
    if (e->n < e->cap)
        e->buf[e->n] = word;
    else
        e->bad = 1;
    e->n++;
}

static int32_t words_to(const struct HJEmit *e, uintptr_t target)
{
    return (int32_t)(((intptr_t)target - (intptr_t)(e->origin + 4u * e->n)) / 4);
}

/* Point the local branch at index 'at' to index 'to'. */
static void patch(struct HJEmit *e, unsigned at, unsigned to)
{
    int32_t off = (int32_t)to - (int32_t)at;
    uint32_t w;

    if (at >= e->cap || to > e->cap)
    {
        e->bad = 1;
        return;
    }
    w = e->buf[at];
    if ((w & 0x7C000000u) == 0x14000000u)
        w = (w & 0xFC000000u) | ((uint32_t)off & 0x03FFFFFFu);
    else if ((w & 0x7E000000u) == 0x36000000u)
    {
        if (off < -8192 || off > 8191)
            e->bad = 1;
        w = (w & 0xFFF8001Fu) | (((uint32_t)off & 0x3FFFu) << 5);
    }
    else
    {
        if (off < -262144 || off > 262143)
            e->bad = 1;
        w = (w & 0xFF00001Fu) | (((uint32_t)off & 0x7FFFFu) << 5);
    }
    e->buf[at] = w;
}

static void emit_mov32(struct HJEmit *e, int rd, uint32_t v)
{
    uint32_t field;

    if ((v >> 16) == 0)
        put(e, a64_movw(0, 2, rd, v, 0));
    else if ((v & 0xFFFFu) == 0)
        put(e, a64_movw(0, 2, rd, v >> 16, 1));
    else if ((v >> 16) == 0xFFFFu)
        put(e, a64_movw(0, 0, rd, ~v & 0xFFFFu, 0));
    else if ((v & 0xFFFFu) == 0xFFFFu)
        put(e, a64_movw(0, 0, rd, (~v >> 16) & 0xFFFFu, 1));
    else if (a64_bitmask(v, 0, &field) == 0)
        put(e, a64_logic_imm(0, 1, rd, ZR, field));
    else
    {
        put(e, a64_movw(0, 2, rd, v & 0xFFFFu, 0));
        put(e, a64_movw(0, 3, rd, v >> 16, 1));
    }
}

/* ------------------------------------------------------------------
   Host registers
   ------------------------------------------------------------------ */

/* Host registers inside translated code. D0-D7 live in w0-w7 and A0-A7 in
   w8-w15 from the enter trampoline to the exit trampoline. x16, x17 and
   x18 are caller-saved: C code called from translated code may change
   them, so the slow path glue keeps x16 and x18 around its call and takes
   the result in x17. x19 to x28 are callee-saved and the trampolines save
   them; x23 is saved with x24 and has no use. */
#define REG_D(n)  (n)
#define REG_A(n)  (8 + (n))
#define R_ADDR    16  /* guest address of an access; the slow path keeps it */
#define R_VAL     17  /* value loaded, or to be stored */
#define R_SRC     18  /* immediate operand; the slow path keeps it */
#define R_STATE   19
#define R_MEM     20
#define R_FLAGS   21  /* X N Z C V in bits 4..0: NZCV in the order of A64 */
#define R_BUDGET  22
#define R_LIMIT   24  /* mem_size - 3. A successful host write overlapping a
                         read/write host range makes this 0 until run cleanup. */
#define R_SCR     25  /* scratch inside an access; slow path kind */
#define R_F1      26  /* flag scratch */
#define R_F2      27  /* flag scratch; guest PC for the slow path */
#define R_RES     28  /* result kept across a memory access */


#define HJ_SCRATCH_WORDS (HJ_SCRATCH_BYTES / 4u)
#define HJ_MAX_STUBS 1024u

#define HJ_NO_BRANCH (~0u)

struct HJStub
{
    unsigned br1, br2, br3, back;   /* br3: HJ_NO_BRANCH when there is none */
    uint8_t kind, areg, yield_mode, yield_flags, flag_size;
    int8_t dst_reg, flag_src;
    int32_t disp;
    uint32_t pc, next_pc;
};

struct HJTrans
{
    struct HJEmit e;
    uintptr_t g_exit, g_lookup, g_budget, g_slow[SLOW_KINDS];
    uint32_t start;
    const struct HJInsn *in;
    struct HJStub stub[HJ_MAX_STUBS];
    unsigned nstub;
    int library_mode;
    uint8_t can_yield;
};


static void emit_glue_jump(struct HJTrans *t, uintptr_t glue)
{
    put(&t->e, a64_b(words_to(&t->e, glue)));
}

/* Continue at a known guest address: a back edge to this block stays in
   it while the budget lasts, anything else goes through the lookup. */
static void emit_exit_to(struct HJTrans *t, uint32_t target)
{
    struct HJEmit *e = &t->e;

    if (target == t->start)
    {
        put(e, a64_addsub_imm(0, 1, 1, R_BUDGET, R_BUDGET, 1, 0));
        put(e, a64_bcond(A64_NE, -(int32_t)e->n));
        emit_mov32(e, R_ADDR, target);
        emit_glue_jump(t, t->g_budget);
        return;
    }
    emit_mov32(e, R_ADDR, target);
    emit_glue_jump(t, t->g_lookup);
}

static void emit_exit_reason(struct HJTrans *t, uint32_t pc, int reason)
{
    emit_mov32(&t->e, R_ADDR, pc);
    emit_mov32(&t->e, R_VAL, (uint32_t)reason);
    emit_glue_jump(t, t->g_exit);
}

static struct HJStub *new_stub(struct HJTrans *t)
{
    struct HJStub *s;

    if (t->nstub >= HJ_MAX_STUBS)
    {
        t->e.bad = 1;
        return NULL;
    }
    s = &t->stub[t->nstub++];
    s->br3 = HJ_NO_BRANCH;
    s->yield_mode = HJ_YIELD_NONE;
    s->yield_flags = HJ_YF_NONE;
    s->flag_size = 0;
    s->dst_reg = -1;
    s->flag_src = -1;
    s->disp = 0;
    s->next_pc = 0;
    return s;
}

/* One guest access through host register 'areg'. Loads leave the value in
   w17; stores take it from w17. The access is made inline only when it
   lies at or below mem_size - 4, inside one 4 KiB page, on a page whose
   flags in the state (host ranges and translated code) leave this
   kind of access direct. A store stub can branch back to the inline
   store for data beside code. Otherwise C handles ranges to the byte
   and longwords as two word accesses. */
static struct HJStub *emit_access(struct HJTrans *t, int kind, int areg)
{
    struct HJEmit *e = &t->e;
    int store = kind >= SLOW_W8;
    int size = (kind == SLOW_R8 || kind == SLOW_W8) ? 0 : (kind == SLOW_R16 || kind == SLOW_W16) ? 1 : 2;
    int scr = store ? R_SCR : R_VAL;
    struct HJStub *s = new_stub(t);

    if (!s)
        return NULL;
    put(e, a64_cmp(areg, R_LIMIT));
    s->br1 = e->n;
    put(e, a64_bcond(A64_HS, 0));
    if (size)
    {
        /* a word or long that ends in the next page */
        put(e, a64_logic_const(0, scr, areg, 0xFFFu));
        put(e, a64_addsub_imm(0, 1, 1, ZR, scr, 0x1000u - (1u << size), 0));
        s->br3 = e->n;
        put(e, a64_bcond(A64_HI, 0));
    }
    put(e, a64_lsr(scr, areg, M68KJIT_PAGE_SHIFT));
    put(e, a64_addsub_reg(1, 0, 0, scr, R_STATE, scr, 0, 0));
    put(e, a64_ldst_uimm(0, 1, scr, scr, ST_PAGES));
    s->br2 = e->n;
    put(e, a64_tbz(1, scr, store ? 1 : 0, 0));
    if (!store)
    {
        put(e, a64_ldst_reg(size, 1, R_VAL, R_MEM, areg));
        if (size == 2)
            put(e, a64_rev32(R_VAL, R_VAL));
        else if (size == 1)
            put(e, a64_rev16(R_VAL, R_VAL));
    }
    else if (size == 0)
        put(e, a64_ldst_reg(0, 0, R_VAL, R_MEM, areg));
    else
    {
        put(e, size == 2 ? a64_rev32(R_SCR, R_VAL) : a64_rev16(R_SCR, R_VAL));
        put(e, a64_ldst_reg(size, 0, R_SCR, R_MEM, areg));
    }
    s->back = e->n;
    s->kind = (uint8_t)kind;
    s->areg = (uint8_t)areg;
    s->pc = t->in->pc;
    return s;
}

/* After a successful final store, the slow stub takes the yield exit only
   if the instruction can yield here and the yield word is set. It materializes
   any deferred flags, finishes any postincrement and exits at the next PC.
   Direct RAM accesses have no inline yield check. See flag_liveness() for
   the flags required at the store boundary. */
static void emit_store(struct HJTrans *t, int kind, int areg,
                       const struct HJEA *post_ea, int post_size)
{
    struct HJStub *s = emit_access(t, kind, areg);

    if (s && t->can_yield)
    {
        int yf = insn_stub_flags(t->in);

        s->yield_mode = HJ_YIELD_STORE;
        s->next_pc = t->in->next;
        if (insn_need_stub_flags(yf, t->in->need))
        {
            s->yield_flags = (uint8_t)yf;
            s->flag_size = t->in->size;
            if (t->in->kind == K_ALUM)
                s->flag_src = (int8_t)t->in->src.reg;
        }
        if (post_ea && post_ea->mode == EA_POST)
        {
            s->dst_reg = (int8_t)post_ea->reg;
            s->disp = step_of(post_size, post_ea->reg);
        }
    }
}

static void emit_add_const(struct HJEmit *e, int rd, int rn, int32_t c);
static void emit_flags_logic(struct HJEmit *e, int reg, int size);
static void emit_flags_const(struct HJEmit *e, uint32_t nz);
static void emit_alu(struct HJTrans *t, int op, int size, int dval, int sval, int out,
                     unsigned need);
static void emit_addx_core(struct HJEmit *e, int sub, int size, int dval, int sval,
                           int want_flags);

static void emit_stub_flags(struct HJTrans *t, const struct HJStub *s)
{
    struct HJEmit *e = &t->e;
    int sval;

    switch (s->yield_flags)
    {
    case HJ_YF_CLR:
        emit_flags_const(e, HJF_Z);
        break;
    case HJ_YF_LOGIC:
        emit_flags_logic(e, R_VAL, s->flag_size);
        break;
    case HJ_YF_ADD:
        sval = s->flag_src >= 0 ? REG_D(s->flag_src) : R_SRC;
        put(e, a64_addsub_reg(0, 1, 0, R_RES, R_VAL, sval, 0, 0));
        emit_alu(t, OP_ADD, s->flag_size, R_RES, sval, R_RES, HJF_ALL);
        break;
    case HJ_YF_SUB:
        sval = s->flag_src >= 0 ? REG_D(s->flag_src) : R_SRC;
        put(e, a64_addsub_reg(0, 0, 0, R_RES, R_VAL, sval, 0, 0));
        emit_alu(t, OP_SUB, s->flag_size, R_RES, sval, R_RES, HJF_ALL);
        break;
    case HJ_YF_NEG:
        put(e, a64_addsub_reg(0, 1, 0, R_RES, ZR, R_VAL, 0, 0));
        emit_alu(t, OP_SUB, s->flag_size, ZR, R_RES, R_RES, HJF_ALL);
        break;
    case HJ_YF_ADDX:
        put(e, a64_ubfx(R_F1, R_FLAGS, 4, 1));
        put(e, a64_addsub_reg(0, 1, 0, R_VAL, R_VAL, R_SRC, 0, 0));
        put(e, a64_addsub_reg(0, 1, 0, R_VAL, R_VAL, R_F1, 0, 0));
        emit_addx_core(e, 0, s->flag_size, R_VAL, R_SRC, 1);
        break;
    case HJ_YF_SUBX:
        put(e, a64_ubfx(R_F1, R_FLAGS, 4, 1));
        put(e, a64_addsub_reg(0, 0, 0, R_VAL, R_VAL, R_SRC, 0, 0));
        put(e, a64_addsub_reg(0, 0, 0, R_VAL, R_VAL, R_F1, 0, 0));
        emit_addx_core(e, 1, s->flag_size, R_VAL, R_SRC, 1);
        break;
    case HJ_YF_NEGX:
        put(e, a64_ubfx(R_F1, R_FLAGS, 4, 1));
        put(e, a64_addsub_reg(0, 1, 0, R_VAL, ZR, R_VAL, 0, 0));
        put(e, a64_addsub_reg(0, 1, 0, R_VAL, R_VAL, R_F1, 0, 0));
        emit_addx_core(e, 1, s->flag_size, ZR, R_VAL, 1);
        break;
    default:
        break;
    }
}

/* Only the page test branches here. Probe a little-endian window of
   two bitmap bytes, then branch to the store just after that test. */
static void emit_store_probe(struct HJEmit *e, const struct HJStub *s)
{
    int r = s->areg, size = s->kind - SLOW_W8;
    unsigned slow, direct;

    put(e, a64_ldst_uimm(3, 1, R_SCR, R_STATE, ST_MARKS));
    put(e, a64_lsr(R_F2, r, M68KJIT_PAGE_SHIFT));
    put(e, a64_addsub_reg(1, 0, 0, R_SCR, R_SCR, R_F2, 0, 2));
    put(e, a64_ldst_uimm(2, 1, R_SCR, R_SCR, 0));
    put(e, a64_cmp(R_SCR, ZR));
    slow = e->n;
    put(e, a64_bcond(A64_LE, 0));
    put(e, a64_ldst_uimm(3, 1, R_F2, R_STATE, ST_SAVED));
    put(e, a64_addsub_reg(1, 0, 0, R_SCR, R_F2, R_SCR, 0, 0));
    put(e, a64_ubfx(R_F2, r, 4, 8));
    put(e, a64_ldst_reg(1, 1, R_SCR, R_SCR, R_F2));
    put(e, a64_ubfx(R_F2, r, 1, 3));
    put(e, a64_shiftv(0, 1, R_SCR, R_SCR, R_F2));
    if (!size)
        put(e, a64_logic_const(3, ZR, R_SCR, 1));
    else
    {
        /* UBFIZ: the low address bit selects one extra word. */
        put(e, a64_bitfield(0, 2, R_F2, r, 32 - size, 0));
        put(e, a64_logic_const(1, R_F2, R_F2, (1u << size) - 1));
        put(e, a64_tst(R_SCR, R_F2));
    }
    direct = e->n;
    put(e, a64_bcond(A64_EQ, 0));
    patch(e, direct, s->br2 + 1);
    patch(e, slow, e->n);
}

static void emit_stubs(struct HJTrans *t)
{
    struct HJEmit *e = &t->e;
    unsigned i;

    for (i = 0; i < t->nstub; i++)
    {
        const struct HJStub *s = &t->stub[i];

        patch(e, s->br2, e->n);
        if (s->kind >= SLOW_W8 && s->kind <= SLOW_W32)
            emit_store_probe(e, s);
        patch(e, s->br1, e->n);
        if (s->br3 != HJ_NO_BRANCH)
            patch(e, s->br3, e->n);
        if (s->areg != R_ADDR)
            put(e, a64_mov(R_ADDR, s->areg));
        emit_mov32(e, R_F2, s->pc);
        put(e, a64_bl(words_to(e, t->g_slow[s->kind])));
        if (s->yield_mode != HJ_YIELD_NONE)
        {
            unsigned br_cont, br_more = HJ_NO_BRANCH;

            put(e, a64_ldst_uimm(2, 1, R_F2, R_STATE, ST_YIELD));
            br_cont = e->n;
            put(e, a64_cbz(0, 0, R_F2, 0));
            if (s->yield_mode == HJ_YIELD_BF_W32)
            {
                put(e, a64_logic_const(0, R_SCR, R_SRC, 7u));
                put(e, a64_addsub_reg(0, 0, 0, R_SCR, R_SCR, R_F1, 0, 0));
                put(e, a64_addsub_imm(0, 1, 1, ZR, R_SCR, 32, 0));
                br_more = e->n;
                put(e, a64_bcond(A64_HI, 0));
            }
            if (s->yield_flags != HJ_YF_NONE)
                emit_stub_flags(t, s);
            if (s->yield_mode == HJ_YIELD_LINK)
            {
                if (s->dst_reg != 7)
                    put(e, a64_mov(REG_A(s->dst_reg), REG_A(7)));
                emit_add_const(e, REG_A(7), REG_A(7), s->disp);
            }
            else if (s->dst_reg >= 0)
                put(e, a64_addsub_imm(0, 0, 0, REG_A(s->dst_reg), REG_A(s->dst_reg),
                                      (uint32_t)s->disp, 0));
            emit_exit_reason(t, s->next_pc, HJ_EXIT_YIELD);
            patch(e, br_cont, e->n);
            if (br_more != HJ_NO_BRANCH)
                patch(e, br_more, e->n);
        }
        put(e, a64_b((int32_t)s->back - (int32_t)e->n));
    }
}

/* rd = rn + c, 32-bit wrap. */
static void emit_add_const(struct HJEmit *e, int rd, int rn, int32_t c)
{
    uint32_t mag = c < 0 ? (uint32_t)(-(int64_t)c) : (uint32_t)c;

    if (c == 0)
    {
        if (rd != rn)
            put(e, a64_mov(rd, rn));
    }
    else if (mag < 4096)
        put(e, a64_addsub_imm(0, c < 0, 0, rd, rn, mag, 0));
    else
    {
        emit_mov32(e, R_SCR, (uint32_t)c);
        put(e, a64_addsub_reg(0, 0, 0, rd, rn, R_SCR, 0, 0));
    }
}

static void emit_index(struct HJTrans *t, int base, const struct HJEA *ea)
{
    struct HJEmit *e = &t->e;
    int x = -1;

    if (!ea->index_suppressed)
    {
        x = ea->xreg < 8 ? REG_D(ea->xreg) : REG_A(ea->xreg - 8);
        if (!ea->xlong)
        {
            put(e, a64_sxth(R_SCR, x));
            x = R_SCR;
        }
    }
    if (base < 0 || ea->base_suppressed)
    {
        emit_mov32(e, R_ADDR, base < 0 ? ea->value : (uint32_t)ea->disp);
        if (x >= 0)
            put(e, a64_addsub_reg(0, 0, 0, R_ADDR, R_ADDR, x, 0, ea->scale));
        return;
    }
    if (x < 0)
        emit_add_const(e, R_ADDR, base, ea->disp);
    else
    {
        put(e, a64_addsub_reg(0, 0, 0, R_ADDR, base, x, 0, ea->scale));
        emit_add_const(e, R_ADDR, R_ADDR, ea->disp);
    }
}

/* The host register that holds the guest address of a memory operand.
   A predecrement happens here, a postincrement in emit_post(). */
static int emit_address(struct HJTrans *t, const struct HJEA *ea, int size)
{
    struct HJEmit *e = &t->e;
    int an = REG_A(ea->reg);

    switch (ea->mode)
    {
    case EA_IND:
    case EA_POST:
        return an;
    case EA_PRE:
        put(e, a64_addsub_imm(0, 1, 0, an, an, (uint32_t)step_of(size, ea->reg), 0));
        return an;
    case EA_DISP:
        emit_add_const(e, R_ADDR, an, ea->disp);
        return R_ADDR;
    case EA_IDX:
        emit_index(t, an, ea);
        return R_ADDR;
    case EA_PCIDX:
        emit_index(t, -1, ea);
        return R_ADDR;
    default:
        emit_mov32(e, R_ADDR, ea->value);
        return R_ADDR;
    }
}

static void emit_post(struct HJTrans *t, const struct HJEA *ea, int size)
{
    if (ea->mode == EA_POST)
        put(&t->e, a64_addsub_imm(0, 0, 0, REG_A(ea->reg), REG_A(ea->reg),
                                  (uint32_t)step_of(size, ea->reg), 0));
}

static int read_kind(int size) { return size == 1 ? SLOW_R8 : size == 2 ? SLOW_R16 : SLOW_R32; }
static int write_kind(int size) { return size == 1 ? SLOW_W8 : size == 2 ? SLOW_W16 : SLOW_W32; }

/* The host register with a source operand; its low 'size' bytes count. */
static int emit_read(struct HJTrans *t, const struct HJEA *ea, int size)
{
    int areg;

    switch (ea->mode)
    {
    case EA_DN: return REG_D(ea->reg);
    case EA_AN: return REG_A(ea->reg);
    case EA_IMM:
        emit_mov32(&t->e, R_SRC, ea->value);
        return R_SRC;
    default:
        areg = emit_address(t, ea, size);
        emit_access(t, read_kind(size), areg);
        emit_post(t, ea, size);
        return R_VAL;
    }
}

static void emit_insert(struct HJEmit *e, int dn, int val, int size)
{
    if (size == 4)
    {
        if (dn != val)
            put(e, a64_mov(dn, val));
    }
    else
        put(e, a64_bfi(dn, val, 0, 8 * size));
}

static void emit_write(struct HJTrans *t, const struct HJEA *ea, int size, int val)
{
    int areg;

    if (ea->mode == EA_DN)
    {
        emit_insert(&t->e, REG_D(ea->reg), val, size);
        return;
    }
    areg = emit_address(t, ea, size);
    if (val != R_VAL)
        put(&t->e, a64_mov(R_VAL, val));
    emit_store(t, write_kind(size), areg, ea, size);
    emit_post(t, ea, size);
}

/* NZCV of A64 in bits 31..28 into the flags: bits 3..0 keep that order. */
static void emit_nzcv_to_flags(struct HJEmit *e, int sub, int setx)
{
    put(e, a64_mrs_nzcv(R_F1));
    put(e, a64_lsr(R_F1, R_F1, 28));
    if (sub)
        put(e, a64_logic_const(2, R_F1, R_F1, HJF_C));   /* borrow, not carry */
    put(e, a64_bfi(R_FLAGS, R_F1, 0, 4));
    if (setx)
    {
        put(e, a64_lsr(R_F2, R_F1, 1));
        put(e, a64_bfi(R_FLAGS, R_F2, 4, 1));
    }
}

/* After an ADDS or SUBS: what 'need' asks for. */
static void emit_flags_arith(struct HJEmit *e, int sub, unsigned need)
{
    if (need & HJF_NZVC)
        emit_nzcv_to_flags(e, sub, (need & HJF_X) != 0);
    else if (need & HJF_X)
    {
        put(e, a64_cset(R_F2, sub ? A64_LO : A64_HS));
        put(e, a64_bfi(R_FLAGS, R_F2, 4, 1));
    }
}

/* N and Z of the low 'size' bytes of reg; V and C cleared; X kept. */
static void emit_flags_logic(struct HJEmit *e, int reg, int size)
{
    if (size == 4)
        put(e, a64_tst(reg, reg));
    else
    {
        put(e, a64_lsl(R_F1, reg, 32 - 8 * size));
        put(e, a64_tst(R_F1, R_F1));
    }
    emit_nzcv_to_flags(e, 0, 0);
}

static void emit_flags_const(struct HJEmit *e, uint32_t nz)
{
    put(e, a64_logic_const(0, R_FLAGS, R_FLAGS, HJF_X));
    if (nz)
        put(e, a64_logic_const(1, R_FLAGS, R_FLAGS, nz));
}

/* out = dval OP sval on 'size' bytes. A D register out keeps its upper
   bytes; R_RES gets valid low bytes. CMP writes nothing. */
static void emit_alu(struct HJTrans *t, int op, int size, int dval, int sval, int out, unsigned need)
{
    struct HJEmit *e = &t->e;
    int arith = op == OP_ADD || op == OP_SUB || op == OP_CMP;
    int sub = op == OP_SUB || op == OP_CMP;
    unsigned want = need & (op == OP_CMP ? HJF_NZVC : HJF_ALL);
    int keep = op != OP_CMP, shift = 32 - 8 * size;
    int opc = op == OP_AND ? 0 : op == OP_OR ? 1 : 2;

    if (arith)
    {
        int s = want != 0;

        if (size == 4)
        {
            put(e, a64_addsub_reg(0, sub, s, keep ? out : ZR, dval, sval, 0, 0));
            emit_flags_arith(e, sub, want);
            return;
        }
        if (!s)
        {
            if (keep)
            {
                put(e, a64_addsub_reg(0, sub, 0, R_SCR, dval, sval, 0, 0));
                emit_insert(e, out, R_SCR, out == R_RES ? 4 : size);
            }
            return;
        }
        put(e, a64_lsl(R_SCR, dval, shift));
        put(e, a64_addsub_reg(0, sub, 1, keep ? R_SCR : ZR, R_SCR, sval, 0, shift));
        emit_flags_arith(e, sub, want);
        if (keep)
        {
            put(e, a64_lsr(R_SCR, R_SCR, shift));
            emit_insert(e, out, R_SCR, out == R_RES ? 4 : size);
        }
        return;
    }
    if (size == 4)
    {
        if (want && op == OP_AND)
        {
            put(e, a64_logic_reg(0, 3, 0, out, dval, sval, 0, 0));
            emit_nzcv_to_flags(e, 0, 0);
            return;
        }
        put(e, a64_logic_reg(0, opc, 0, out, dval, sval, 0, 0));
        if (want)
            emit_flags_logic(e, out, 4);
        return;
    }
    put(e, a64_logic_reg(0, opc, 0, R_SCR, dval, sval, 0, 0));
    if (want)
        emit_flags_logic(e, R_SCR, size);
    emit_insert(e, out, R_SCR, out == R_RES ? 4 : size);
}

/* A branch, still to be patched, taken when the 68k condition holds.
   Returns its index, or ~0u for F. */
static unsigned emit_cond_branch(struct HJEmit *e, int cond)
{
    unsigned at;
    static const int8_t bit[16] = { -1, -1, -1, -1, 1, 1, 2, 2, 0, 0, 3, 3, -1, -1, -1, -1 };

    switch (cond)
    {
    case 0:
        at = e->n;
        put(e, a64_b(0));
        return at;
    case 1:
        return ~0u;
    case 2: case 3:
        put(e, a64_logic_const(3, ZR, R_FLAGS, HJF_C | HJF_Z));
        at = e->n;
        put(e, a64_bcond(cond == 2 ? A64_EQ : A64_NE, 0));
        return at;
    case 12: case 13: case 14: case 15:
        put(e, a64_logic_reg(0, 2, 0, R_F1, R_FLAGS, R_FLAGS, 1, 3));      /* V ^ N */
        if (cond >= 14)
            put(e, a64_logic_reg(0, 1, 0, R_F1, R_F1, R_FLAGS, 1, 2));     /* | Z */
        at = e->n;
        put(e, a64_tbz(cond & 1, R_F1, 0, 0));
        return at;
    default:
        at = e->n;
        put(e, a64_tbz(cond & 1, R_FLAGS, bit[cond], 0));
        return at;
    }
}

static void emit_push(struct HJTrans *t, uint32_t value)
{
    struct HJEmit *e = &t->e;

    put(e, a64_addsub_imm(0, 1, 0, REG_A(7), REG_A(7), 4, 0));
    emit_mov32(e, R_VAL, value);
    emit_access(t, SLOW_W32, REG_A(7));
}

/* A Dn, the result register or w17 as the target of a RMW on 'ea'. */
static void emit_rmw(struct HJTrans *t, const struct HJInsn *in, int op, int sval)
{
    int areg = emit_address(t, &in->dst, in->size);

    emit_access(t, read_kind(in->size), areg);
    emit_alu(t, op, in->size, R_VAL, sval, R_RES, in->need);
    if (op != OP_CMP)
    {
        put(&t->e, a64_mov(R_VAL, R_RES));
        emit_store(t, write_kind(in->size), areg, &in->dst, in->size);
    }
    emit_post(t, &in->dst, in->size);
}

static void emit_addx_core(struct HJEmit *e, int sub, int size, int dval, int sval, int want_flags)
{
    int shift = 32 - 8 * size;

    put(e, a64_ubfx(R_F1, R_FLAGS, 4, 1));
    if (size == 4)
    {
        if (sub)
            put(e, a64_addsub_reg(0, 1, 1, ZR, ZR, R_F1, 0, 0));
        else
            put(e, a64_addsub_imm(0, 1, 1, ZR, R_F1, 1, 0));
        put(e, a64_adc_sbc(0, sub, 1, R_SCR, dval, sval));
    }
    else
    {
        put(e, a64_lsl(R_SCR, dval, shift));
        put(e, a64_lsl(R_F2, sval, shift));
        put(e, a64_logic_reg(0, 1, 0, R_F2, R_F2, R_F1, 0, shift - 1));
        if (!sub)
            put(e, a64_logic_reg(0, 1, 0, R_SCR, R_SCR, R_F1, 0, shift - 1));
        put(e, a64_addsub_reg(0, sub, 1, R_SCR, R_SCR, R_F2, 0, 0));
    }
    if (want_flags)
    {
        put(e, a64_mrs_nzcv(R_F1));
        put(e, a64_lsr(R_F1, R_F1, 28));
        if (sub)
            put(e, a64_logic_const(2, R_F1, R_F1, HJF_C));
    }
    if (size < 4)
        put(e, a64_lsr(R_SCR, R_SCR, shift));
    if (want_flags)
    {
        put(e, a64_tst(R_SCR, R_SCR));
        put(e, a64_cset(R_F2, A64_EQ));
        put(e, a64_logic_reg(0, 0, 0, R_F2, R_F2, R_FLAGS, 1, 2));
        put(e, a64_bfi(R_F1, R_F2, 2, 1));
        put(e, a64_bfi(R_FLAGS, R_F1, 0, 4));
        put(e, a64_lsr(R_F2, R_F1, 1));
        put(e, a64_bfi(R_FLAGS, R_F2, 4, 1));
    }
}

static void emit_addx(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int size = in->size, sub = in->op == OP_SUB;
    int dval, sval, areg = -1;

    if (in->count == 1)
    {
        dval = ZR;
        if (in->dst.mode == EA_DN)
            sval = REG_D(in->dst.reg);
        else
        {
            areg = emit_address(t, &in->dst, size);
            emit_access(t, read_kind(size), areg);
            sval = R_VAL;
        }
    }
    else if (in->dst.mode == EA_DN)
    {
        sval = REG_D(in->src.reg);
        dval = REG_D(in->dst.reg);
    }
    else
    {
        int ay = REG_A(in->src.reg), ax = REG_A(in->dst.reg);

        put(e, a64_addsub_imm(0, 1, 0, ay, ay, (uint32_t)step_of(size, in->src.reg), 0));
        emit_access(t, read_kind(size), ay);
        put(e, a64_mov(R_SRC, R_VAL));
        put(e, a64_addsub_imm(0, 1, 0, ax, ax, (uint32_t)step_of(size, in->dst.reg), 0));
        emit_access(t, read_kind(size), ax);
        sval = R_SRC;
        dval = R_VAL;
        areg = ax;
    }
    emit_addx_core(e, sub, size, dval, sval, in->need != 0);
    if (in->dst.mode == EA_DN)
        emit_insert(e, REG_D(in->dst.reg), R_SCR, size);
    else
    {
        put(e, a64_mov(R_VAL, R_SCR));
        emit_store(t, write_kind(size), areg, in->count == 1 ? &in->dst : NULL, size);
        if (in->count == 1)
            emit_post(t, &in->dst, size);
    }
}

static void emit_bit(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int v, areg;

    if (in->src.mode == EA_IMM)
    {
        unsigned bit = in->src.value & (in->dst.mode == EA_DN ? 31u : 7u);

        emit_mov32(e, R_RES, 1u << bit);
    }
    else
    {
        int sreg = REG_D(in->src.reg);

        if (in->dst.mode != EA_DN)
        {
            put(e, a64_logic_const(0, R_F1, sreg, 7u));
            sreg = R_F1;
        }
        emit_mov32(e, R_RES, 1u);
        put(e, a64_lslv(R_RES, R_RES, sreg));
    }
    if (in->op == BIT_TST)
    {
        v = emit_read(t, &in->dst, in->size);
        if (in->need & HJF_Z)
        {
            put(e, a64_tst(v, R_RES));
            put(e, a64_cset(R_F1, A64_EQ));
            put(e, a64_bfi(R_FLAGS, R_F1, 2, 1));
        }
        return;
    }
    v = in->dst.mode == EA_DN ? REG_D(in->dst.reg) : R_VAL;
    areg = in->dst.mode == EA_DN ? -1 : emit_address(t, &in->dst, 1);
    if (areg >= 0)
        emit_access(t, SLOW_R8, areg);
    if (in->need & HJF_Z)
    {
        put(e, a64_tst(v, R_RES));
        put(e, a64_cset(R_F1, A64_EQ));
        put(e, a64_bfi(R_FLAGS, R_F1, 2, 1));
    }
    if (in->op == BIT_CHG)
        put(e, a64_logic_reg(0, 2, 0, v, v, R_RES, 0, 0));
    else if (in->op == BIT_CLR)
        put(e, a64_logic_reg(0, 0, 1, v, v, R_RES, 0, 0));
    else
        put(e, a64_logic_reg(0, 1, 0, v, v, R_RES, 0, 0));
    if (areg >= 0)
    {
        emit_store(t, SLOW_W8, areg, &in->dst, 1);
        emit_post(t, &in->dst, 1);
    }
}

static void emit_mull(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int dl = REG_D(in->dst.reg), dh = REG_D(in->count & 7);
    int quad = (in->count >> 3) & 1, is_signed = in->op;
    int v = emit_read(t, &in->src, 4);

    put(e, is_signed ? a64_smull(R_SCR, v, dl) : a64_umull(R_SCR, v, dl));
    if (quad)
    {
        put(e, a64_bitfield(1, 2, dh, R_SCR, 32, 63));
        put(e, a64_mov(dl, R_SCR));
        if (in->need & HJF_NZVC)
        {
            put(e, a64_logic_reg(1, 3, 0, ZR, R_SCR, R_SCR, 0, 0));
            emit_nzcv_to_flags(e, 0, 0);
        }
        return;
    }
    put(e, a64_mov(dl, R_SCR));
    if (in->need & HJF_NZVC)
    {
        put(e, a64_tst(dl, dl));
        put(e, a64_mrs_nzcv(R_F1));
        put(e, a64_lsr(R_F1, R_F1, 28));
        if (is_signed)
        {
            put(e, a64_bitfield(1, 0, R_F2, dl, 0, 31));
            put(e, a64_addsub_reg(1, 1, 1, ZR, R_SCR, R_F2, 0, 0));
        }
        else
        {
            put(e, a64_bitfield(1, 2, R_F2, R_SCR, 32, 63));
            put(e, a64_addsub_imm(0, 1, 1, ZR, R_F2, 0, 0));
        }
        put(e, a64_cset(R_F2, A64_NE));
        put(e, a64_bfi(R_F1, R_F2, 0, 1));
        put(e, a64_bfi(R_FLAGS, R_F1, 0, 4));
    }
}

/* A zero divisor ends the block at the instruction with nothing of it
   done (STOP_EXCEPTION, vector 5): on that path only, the postincrement
   or predecrement emit_read() made to the source address register is
   undone. Other modes changed no register. */
static void emit_undo_step(struct HJTrans *t, const struct HJEA *ea, int size)
{
    int an = REG_A(ea->reg);

    if (ea->mode == EA_POST)
        put(&t->e, a64_addsub_imm(0, 1, 0, an, an, (uint32_t)step_of(size, ea->reg), 0));
    else if (ea->mode == EA_PRE)
        put(&t->e, a64_addsub_imm(0, 0, 0, an, an, (uint32_t)step_of(size, ea->reg), 0));
}

/* Before a division reads its divisor from memory: when that read would
   reach the host (a READ_HOST range, or outside guest memory), the block
   ends at the division with nothing of it done and no host call made, as
   STOP_UNSUPPORTED, so that the host can execute the division itself,
   once. The inline test is the one of emit_access(); what it cannot decide
   goes to a probe in C, which applies the rule of the contract without an
   access. No mode of the subset reads memory to form the address. */
static void emit_div_probe(struct HJTrans *t, const struct HJInsn *in, int size)
{
    struct HJEmit *e = &t->e;
    const struct HJEA *ea = &in->src;
    struct HJStub *s;
    unsigned br_direct;
    int areg;

    if (ea->mode == EA_DN || ea->mode == EA_AN || ea->mode == EA_IMM)
        return;
    if (ea->mode == EA_PRE)
    {
        put(e, a64_addsub_imm(0, 1, 0, R_ADDR, REG_A(ea->reg), (uint32_t)step_of(size, ea->reg), 0));
        areg = R_ADDR;
    }
    else
        areg = emit_address(t, ea, size);   /* no guest register changes in these modes */
    s = new_stub(t);
    if (!s)
        return;
    emit_mov32(e, R_VAL, 0);
    put(e, a64_cmp(areg, R_LIMIT));
    s->br1 = e->n;
    put(e, a64_bcond(A64_HS, 0));
    put(e, a64_logic_const(0, R_SCR, areg, 0xFFFu));
    put(e, a64_addsub_imm(0, 1, 1, ZR, R_SCR, 0x1000u - (uint32_t)size, 0));
    s->br3 = e->n;
    put(e, a64_bcond(A64_HI, 0));
    put(e, a64_lsr(R_SCR, areg, M68KJIT_PAGE_SHIFT));
    put(e, a64_addsub_reg(1, 0, 0, R_SCR, R_STATE, R_SCR, 0, 0));
    put(e, a64_ldst_uimm(0, 1, R_SCR, R_SCR, ST_PAGES));
    s->br2 = e->n;
    put(e, a64_tbz(1, R_SCR, 0, 0));
    s->back = e->n;
    s->kind = (uint8_t)(size == 2 ? SLOW_P16 : SLOW_P32);
    s->areg = (uint8_t)areg;
    s->pc = in->pc;
    br_direct = e->n;
    put(e, a64_cbz(0, 0, R_VAL, 0));
    emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
    patch(e, br_direct, e->n);
}

/* Dn / <ea>.W into remainder:quotient. The signed division is made in 64
   bits, so that 0x80000000 / -1 shows as a quotient that does not fit in a
   word, like any other. On overflow V is set and C cleared, and Dn, N and
   Z stay as they were. */
static void emit_divw(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int dn = REG_D(in->dst.reg), is_signed = in->op;
    unsigned br_nz, br_ovf, br_done;
    int v;

    emit_div_probe(t, in, 2);
    v = emit_read(t, &in->src, 2);

    put(e, is_signed ? a64_bitfield(1, 0, R_SRC, v, 0, 15) : a64_uxth(R_SRC, v));
    br_nz = e->n;
    put(e, a64_cbz(0, 1, R_SRC, 0));
    emit_undo_step(t, &in->src, 2);
    emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
    patch(e, br_nz, e->n);
    if (is_signed)
    {
        put(e, a64_bitfield(1, 0, R_RES, dn, 0, 31));
        put(e, a64_div(1, 1, R_SCR, R_RES, R_SRC));
        put(e, a64_msub(1, R_F1, R_SCR, R_SRC, R_RES));
        put(e, a64_bitfield(1, 0, R_F2, R_SCR, 0, 15));
        put(e, a64_addsub_reg(1, 1, 1, ZR, R_SCR, R_F2, 0, 0));
    }
    else
    {
        put(e, a64_div(0, 0, R_SCR, dn, R_SRC));
        put(e, a64_msub(0, R_F1, R_SCR, R_SRC, dn));
        put(e, a64_uxth(R_F2, R_SCR));
        put(e, a64_cmp(R_SCR, R_F2));
    }
    br_ovf = e->n;
    put(e, a64_bcond(A64_NE, 0));
    put(e, a64_uxth(dn, R_SCR));
    put(e, a64_bfi(dn, R_F1, 16, 16));
    if (in->need & HJF_NZVC)
        emit_flags_logic(e, dn, 2);
    br_done = e->n;
    put(e, a64_b(0));
    patch(e, br_ovf, e->n);
    if (in->need & HJF_C)
        put(e, a64_logic_const(0, R_FLAGS, R_FLAGS, ~HJF_C));
    if (in->need & HJF_V)
        put(e, a64_logic_const(1, R_FLAGS, R_FLAGS, HJF_V));
    patch(e, br_done, e->n);
}

/* Dr:Dq / <ea>.L, or Dq / <ea>.L, into Dq with the remainder in Dr. Only
   the unsigned division of 32 bits by 32 cannot overflow; the others are
   made in 64 bits and their quotient checked. */
static void emit_divl(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int dq = REG_D(in->dst.reg), dr = REG_D(in->count & 7);
    int quad = (in->count >> 3) & 1, is_signed = in->op;
    unsigned br_nz, br_ovf, br_done;
    int v;

    emit_div_probe(t, in, 4);
    v = emit_read(t, &in->src, 4);

    br_nz = e->n;
    put(e, a64_cbz(0, 1, v, 0));
    emit_undo_step(t, &in->src, 4);
    emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
    patch(e, br_nz, e->n);
    if (!quad && !is_signed)
    {
        /* 32 bits by 32 bits, unsigned: the quotient always fits */
        put(e, a64_div(0, 0, R_SCR, dq, v));
        put(e, a64_msub(0, R_F1, R_SCR, v, dq));
        put(e, a64_mov(dr, R_F1));
        put(e, a64_mov(dq, R_SCR));
        if (in->need & HJF_NZVC)
            emit_flags_logic(e, dq, 4);
        return;
    }
    if (quad)
    {
        put(e, a64_mov(R_RES, dq));
        put(e, a64_bitfield(1, 1, R_RES, dr, 32, 31));
    }
    else
        /* a signed dividend of 32 bits, divided in 64 like the long one:
           0x80000000 / -1 then shows as the quotient that does not fit */
        put(e, a64_bitfield(1, 0, R_RES, dq, 0, 31));
    if (is_signed)
        put(e, a64_bitfield(1, 0, R_SRC, v, 0, 31));
    else
        put(e, a64_mov(R_SRC, v));
    put(e, a64_div(1, is_signed, R_SCR, R_RES, R_SRC));
    put(e, a64_msub(1, R_F1, R_SCR, R_SRC, R_RES));
    if (is_signed)
    {
        put(e, a64_bitfield(1, 0, R_F2, R_SCR, 0, 31));
        put(e, a64_addsub_reg(1, 1, 1, ZR, R_SCR, R_F2, 0, 0));
    }
    else
    {
        put(e, a64_bitfield(1, 2, R_F2, R_SCR, 32, 63));
        put(e, a64_addsub_imm(0, 1, 1, ZR, R_F2, 0, 0));
    }
    br_ovf = e->n;
    put(e, a64_bcond(A64_NE, 0));
    put(e, a64_mov(dr, R_F1));
    put(e, a64_mov(dq, R_SCR));
    if (in->need & HJF_NZVC)
        emit_flags_logic(e, dq, 4);
    br_done = e->n;
    put(e, a64_b(0));
    patch(e, br_ovf, e->n);
    /* overflow, as in the word division: V set and C cleared; the
       registers, N and Z stay as they were */
    if (in->need & HJF_C)
        put(e, a64_logic_const(0, R_FLAGS, R_FLAGS, ~HJF_C));
    if (in->need & HJF_V)
        put(e, a64_logic_const(1, R_FLAGS, R_FLAGS, HJF_V));
    patch(e, br_done, e->n);
}

static void emit_bf(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    uint16_t ext = in->mask;
    int dn = (ext >> 12) & 7;
    int do_reg = (ext >> 11) & 1, of = (ext >> 6) & 31;
    int dw_reg = (ext >> 5) & 1, wi = ext & 31;
    int modifies = in->op == BF_CHG || in->op == BF_CLR ||
                   in->op == BF_SET || in->op == BF_INS;
    unsigned br_no5, br_no5_w;

    if (in->dst.mode != EA_DN)
    {
        int areg = emit_address(t, &in->dst, 1);

        if (areg != R_ADDR)
            put(e, a64_mov(R_ADDR, areg));
    }
    if (do_reg)
        put(e, a64_mov(R_SRC, REG_D(of & 7)));
    else
        emit_mov32(e, R_SRC, (uint32_t)of);
    if (dw_reg)
    {
        put(e, a64_addsub_imm(0, 1, 0, R_F1, REG_D(wi & 7), 1, 0));
        put(e, a64_logic_const(0, R_F1, R_F1, 31u));
        put(e, a64_addsub_imm(0, 0, 0, R_F1, R_F1, 1, 0));
    }
    else
        emit_mov32(e, R_F1, wi ? (uint32_t)wi : 32u);
    emit_mov32(e, R_F2, 32u);
    put(e, a64_addsub_reg(0, 1, 0, R_F2, R_F2, R_F1, 0, 0));

    if (in->dst.mode == EA_DN)
    {
        int dy = REG_D(in->dst.reg);

        put(e, a64_addsub_reg(0, 1, 0, R_SCR, ZR, R_SRC, 0, 0));
        put(e, a64_shiftv(0, 3, R_RES, dy, R_SCR));
        if (in->op == BF_INS)
        {
            put(e, a64_shiftv(0, 0, R_SCR, REG_D(dn), R_F2));
            put(e, a64_movw(0, 0, R_F1, 0, 0));
            put(e, a64_shiftv(0, 0, R_F1, R_F1, R_F2));
            put(e, a64_logic_reg(0, 0, 1, R_RES, R_RES, R_F1, 0, 0));
            put(e, a64_logic_reg(0, 1, 0, R_RES, R_RES, R_SCR, 0, 0));
            put(e, a64_shiftv(0, 3, dy, R_RES, R_SRC));
            if (in->need & HJF_NZVC)
                emit_flags_logic(e, R_SCR, 4);
            return;
        }
        put(e, a64_shiftv(0, 1, R_SCR, R_RES, R_F2));
        put(e, a64_shiftv(0, 0, R_SCR, R_SCR, R_F2));
        switch (in->op)
        {
        case BF_TST:
            break;
        case BF_EXTU:
            put(e, a64_shiftv(0, 1, REG_D(dn), R_RES, R_F2));
            break;
        case BF_EXTS:
            put(e, a64_shiftv(0, 2, REG_D(dn), R_RES, R_F2));
            break;
        case BF_FFO:
            put(e, a64_clz(R_F2, R_SCR));
            put(e, a64_cmp(R_F2, R_F1));
            put(e, a64_csel(0, R_F2, R_F2, R_F1, A64_LO));
            put(e, a64_addsub_reg(0, 0, 0, REG_D(dn), R_SRC, R_F2, 0, 0));
            break;
        default:
            put(e, a64_movw(0, 0, R_F1, 0, 0));
            put(e, a64_shiftv(0, 0, R_F1, R_F1, R_F2));
            if (in->op == BF_CHG)
                put(e, a64_logic_reg(0, 2, 0, R_RES, R_RES, R_F1, 0, 0));
            else if (in->op == BF_CLR)
                put(e, a64_logic_reg(0, 0, 1, R_RES, R_RES, R_F1, 0, 0));
            else
                put(e, a64_logic_reg(0, 1, 0, R_RES, R_RES, R_F1, 0, 0));
            put(e, a64_shiftv(0, 3, dy, R_RES, R_SRC));
            break;
        }
        if (in->need & HJF_NZVC)
            emit_flags_logic(e, R_SCR, 4);
        return;
    }

    put(e, a64_addsub_reg(0, 0, 0, R_ADDR, R_ADDR, R_SRC, 2, 3));
    emit_access(t, SLOW_R32, R_ADDR);
    put(e, a64_mov(R_RES, R_VAL));
    put(e, a64_bitfield(1, 2, R_RES, R_RES, 56, 55));
    if (!modifies)
    {
        put(e, a64_logic_const(0, R_SCR, R_SRC, 7u));
        put(e, a64_addsub_reg(0, 0, 0, R_SCR, R_SCR, R_F1, 0, 0));
        put(e, a64_addsub_imm(0, 1, 1, ZR, R_SCR, 32, 0));
        br_no5 = e->n;
        put(e, a64_bcond(A64_LS, 0));
        put(e, a64_addsub_imm(0, 0, 0, R_ADDR, R_ADDR, 4, 0));
        emit_access(t, SLOW_R8, R_ADDR);
        put(e, a64_addsub_imm(0, 1, 0, R_ADDR, R_ADDR, 4, 0));
        put(e, a64_logic_reg(1, 1, 0, R_RES, R_RES, R_VAL, 0, 0));
        patch(e, br_no5, e->n);
    }
    emit_mov32(e, R_F2, 32u);
    put(e, a64_addsub_reg(0, 1, 0, R_F2, R_F2, R_F1, 0, 0));

    if (in->op == BF_TST || in->op == BF_EXTU || in->op == BF_EXTS || in->op == BF_FFO)
    {
        put(e, a64_logic_const(0, R_SCR, R_SRC, 7u));
        put(e, a64_shiftv(1, 0, R_SCR, R_RES, R_SCR));
        put(e, a64_bitfield(1, 2, R_SCR, R_SCR, 8, 63));
        put(e, a64_shiftv(0, 1, R_SCR, R_SCR, R_F2));
        if (in->op == BF_EXTU)
            put(e, a64_mov(REG_D(dn), R_SCR));
        put(e, a64_shiftv(0, 0, R_SCR, R_SCR, R_F2));
        if (in->op == BF_EXTS)
            put(e, a64_shiftv(0, 2, REG_D(dn), R_SCR, R_F2));
        else if (in->op == BF_FFO)
        {
            put(e, a64_clz(R_F2, R_SCR));
            put(e, a64_cmp(R_F2, R_F1));
            put(e, a64_csel(0, R_F2, R_F2, R_F1, A64_LO));
            put(e, a64_addsub_reg(0, 0, 0, REG_D(dn), R_SRC, R_F2, 0, 0));
        }
        if (in->need & HJF_NZVC)
            emit_flags_logic(e, R_SCR, 4);
        return;
    }

    if (in->op == BF_INS)
        put(e, a64_shiftv(0, 0, R_SCR, REG_D(dn), R_F2));
    else
    {
        put(e, a64_logic_const(0, R_SCR, R_SRC, 7u));
        put(e, a64_shiftv(1, 0, R_SCR, R_RES, R_SCR));
        put(e, a64_bitfield(1, 2, R_SCR, R_SCR, 8, 63));
        put(e, a64_shiftv(0, 1, R_SCR, R_SCR, R_F2));
        put(e, a64_shiftv(0, 0, R_SCR, R_SCR, R_F2));
    }
    if (in->need & HJF_NZVC)
    {
        put(e, a64_tst(R_SCR, R_SCR));
        put(e, a64_mrs_nzcv(R_VAL));
        put(e, a64_lsr(R_VAL, R_VAL, 28));
        put(e, a64_bfi(R_FLAGS, R_VAL, 0, 4));
    }
    put(e, a64_movw(0, 0, R_VAL, 0, 0));
    put(e, a64_shiftv(0, 0, R_VAL, R_VAL, R_F2));
    put(e, a64_bitfield(1, 2, R_VAL, R_VAL, 56, 55));
    put(e, a64_logic_const(0, R_F2, R_SRC, 7u));
    put(e, a64_shiftv(1, 1, R_VAL, R_VAL, R_F2));
    if (in->op == BF_CHG)
        put(e, a64_logic_reg(1, 2, 0, R_RES, R_RES, R_VAL, 0, 0));
    else if (in->op == BF_CLR)
        put(e, a64_logic_reg(1, 0, 1, R_RES, R_RES, R_VAL, 0, 0));
    else if (in->op == BF_SET)
        put(e, a64_logic_reg(1, 1, 0, R_RES, R_RES, R_VAL, 0, 0));
    else
    {
        put(e, a64_bitfield(1, 2, R_SCR, R_SCR, 56, 55));
        put(e, a64_shiftv(1, 1, R_SCR, R_SCR, R_F2));
        put(e, a64_logic_reg(1, 0, 1, R_RES, R_RES, R_VAL, 0, 0));
        put(e, a64_logic_reg(1, 1, 0, R_RES, R_RES, R_SCR, 0, 0));
    }
    {
        struct HJStub *s;

        put(e, a64_bitfield(1, 2, R_VAL, R_RES, 8, 63));
        s = emit_access(t, SLOW_W32, R_ADDR);
        if (s && t->can_yield)
        {
            s->yield_mode = HJ_YIELD_BF_W32;
            s->next_pc = in->next;
        }
    }
    put(e, a64_logic_const(0, R_SCR, R_SRC, 7u));
    put(e, a64_addsub_reg(0, 0, 0, R_SCR, R_SCR, R_F1, 0, 0));
    put(e, a64_addsub_imm(0, 1, 1, ZR, R_SCR, 32, 0));
    br_no5_w = e->n;
    put(e, a64_bcond(A64_LS, 0));
    put(e, a64_addsub_imm(0, 0, 0, R_ADDR, R_ADDR, 4, 0));
    /* Moira commits the leading longword before it reads or writes the
       fifth byte. A callback fault here must preserve that completed
       prefix. The trailing byte also contributes to the original field's
       Z flag (or the inserted field for BFINS). */
    emit_access(t, SLOW_R8, R_ADDR);
    put(e, a64_logic_const(0, R_SCR, R_SRC, 7u));
    put(e, a64_addsub_reg(0, 0, 0, R_SCR, R_SCR, R_F1, 0, 0));
    emit_mov32(e, R_F2, 40u);
    put(e, a64_addsub_reg(0, 1, 0, R_F2, R_F2, R_SCR, 0, 0));
    put(e, a64_movw(0, 0, R_RES, 0, 0));
    put(e, a64_shiftv(0, 0, R_RES, R_RES, R_F2));
    put(e, a64_logic_const(0, R_RES, R_RES, 255u));
    if (in->op == BF_INS)
    {
        put(e, a64_shiftv(0, 0, R_SCR, REG_D(dn), R_F2));
        put(e, a64_logic_const(0, R_SCR, R_SCR, 255u));
    }
    else
        put(e, a64_logic_reg(0, 0, 0, R_SCR, R_VAL, R_RES, 0, 0));
    if (in->need & HJF_Z)
    {
        unsigned br_zero = e->n;
        put(e, a64_cbz(0, 0, R_SCR, 0));
        put(e, a64_logic_const(0, R_FLAGS, R_FLAGS, ~HJF_Z));
        patch(e, br_zero, e->n);
    }
    if (in->op == BF_CHG)
        put(e, a64_logic_reg(0, 2, 0, R_VAL, R_VAL, R_RES, 0, 0));
    else if (in->op == BF_CLR)
        put(e, a64_logic_reg(0, 0, 1, R_VAL, R_VAL, R_RES, 0, 0));
    else if (in->op == BF_SET)
        put(e, a64_logic_reg(0, 1, 0, R_VAL, R_VAL, R_RES, 0, 0));
    else
    {
        put(e, a64_logic_reg(0, 0, 1, R_VAL, R_VAL, R_RES, 0, 0));
        put(e, a64_logic_reg(0, 1, 0, R_VAL, R_VAL, R_SCR, 0, 0));
    }
    emit_store(t, SLOW_W8, R_ADDR, NULL, 1);
    patch(e, br_no5_w, e->n);
}

static void emit_cas(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int areg = emit_address(t, &in->dst, in->size);
    int dc = REG_D(in->src.reg), du = REG_D(in->count);
    int shift = 32 - 8 * in->size;
    unsigned br_ne, br_done;

    emit_access(t, read_kind(in->size), areg);
    put(e, a64_mov(R_RES, R_VAL));
    if (in->size == 4)
        put(e, a64_addsub_reg(0, 1, 1, ZR, R_RES, dc, 0, 0));
    else
    {
        put(e, a64_lsl(R_SCR, R_RES, shift));
        put(e, a64_addsub_reg(0, 1, 1, ZR, R_SCR, dc, 0, shift));
    }
    if (in->need & HJF_NZVC)
        emit_nzcv_to_flags(e, 1, 0);
    br_ne = e->n;
    put(e, a64_bcond(A64_NE, 0));
    put(e, a64_mov(R_VAL, du));
    emit_store(t, write_kind(in->size), areg, &in->dst, in->size);
    br_done = e->n;
    put(e, a64_b(0));
    patch(e, br_ne, e->n);
    emit_insert(e, dc, R_RES, in->size);
    patch(e, br_done, e->n);
    emit_post(t, &in->dst, in->size);
}

static void emit_movep(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int dx = REG_D(in->dst.reg), size = in->size, i;

    emit_add_const(e, R_ADDR, REG_A(in->src.reg), in->src.disp);
    if (in->op)
    {
        for (i = 0; i < size; i++)
        {
            int shift = 8 * (size - 1 - i);

            if (shift)
                put(e, a64_lsr(R_VAL, dx, shift));
            else
                put(e, a64_mov(R_VAL, dx));
            if (i + 1 < size)
            {
                emit_access(t, SLOW_W8, R_ADDR);
                put(e, a64_addsub_imm(0, 0, 0, R_ADDR, R_ADDR, 2, 0));
            }
            else
                emit_store(t, SLOW_W8, R_ADDR, NULL, 1);
        }
        return;
    }
    for (i = 0; i < size; i++)
    {
        int shift = 8 * (size - 1 - i);

        emit_access(t, SLOW_R8, R_ADDR);
        if (i == 0)
            put(e, a64_lsl(R_RES, R_VAL, shift));
        else
            put(e, a64_bfi(R_RES, R_VAL, shift, 8));
        if (i + 1 < size)
            put(e, a64_addsub_imm(0, 0, 0, R_ADDR, R_ADDR, 2, 0));
    }
    emit_insert(e, dx, R_RES, size);
}

static void emit_shift(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int dn = REG_D(in->dst.reg), n = in->count;
    unsigned need = in->need;

    if (in->size == 4 && in->src.mode == EA_IMM && in->dst.mode == EA_DN &&
        in->op != SH_ASL && in->op != SH_ROXL && in->op != SH_ROXR)
    {
        switch (in->op)
        {
        case SH_LSL:
            if (need) put(e, a64_ubfx(R_F2, dn, 32 - n, 1));
            put(e, a64_lsl(dn, dn, n));
            break;
        case SH_LSR:
        case SH_ASR:
            if (need) put(e, a64_ubfx(R_F2, dn, n - 1, 1));
            put(e, in->op == SH_LSR ? a64_lsr(dn, dn, n) : a64_asr(dn, dn, n));
            break;
        case SH_ROL:
            put(e, a64_ror(dn, dn, 32 - n));
            if (need) put(e, a64_ubfx(R_F2, dn, 0, 1));
            break;
        default:
            put(e, a64_ror(dn, dn, n));
            if (need) put(e, a64_lsr(R_F2, dn, 31));
            break;
        }
        if (need & HJF_NZVC)
        {
            put(e, a64_tst(dn, dn));
            put(e, a64_mrs_nzcv(R_F1));
            put(e, a64_lsr(R_F1, R_F1, 28));
            put(e, a64_bfi(R_F1, R_F2, 1, 1));
            put(e, a64_bfi(R_FLAGS, R_F1, 0, 4));
        }
        if ((need & HJF_X) && in->op != SH_ROL && in->op != SH_ROR)
            put(e, a64_bfi(R_FLAGS, R_F2, 4, 1));
        return;
    }
    {
        int w = 8 * in->size, shift = 32 - w, areg = -1;
        unsigned br_zero, loop_top;

        if (in->dst.mode == EA_DN)
            put(e, in->size == 1 ? a64_uxtb(R_RES, dn) :
                   in->size == 2 ? a64_uxth(R_RES, dn) : a64_mov(R_RES, dn));
        else
        {
            areg = emit_address(t, &in->dst, 2);
            emit_access(t, SLOW_R16, areg);
            put(e, a64_uxth(R_RES, R_VAL));
        }
        if (in->src.mode == EA_IMM)
            emit_mov32(e, R_SRC, in->count);
        else
            put(e, a64_logic_const(0, R_SRC, REG_D(in->src.reg), 0x3Fu));
        if (in->op == SH_ROXL || in->op == SH_ROXR)
            put(e, a64_ubfx(R_F1, R_FLAGS, 4, 1));
        else
            put(e, a64_mov(R_F1, ZR));
        if (in->op == SH_ASL)
            put(e, a64_mov(R_F2, ZR));
        br_zero = e->n;
        put(e, a64_cbz(0, 0, R_SRC, 0));
        loop_top = e->n;
        switch (in->op)
        {
        case SH_LSL:
            put(e, a64_ubfx(R_F1, R_RES, w - 1, 1));
            put(e, a64_lsl(R_RES, R_RES, 1));
            break;
        case SH_ASL:
            put(e, a64_ubfx(R_F1, R_RES, w - 1, 1));
            put(e, a64_lsl(R_SCR, R_RES, 1));
            put(e, a64_logic_reg(0, 2, 0, R_SCR, R_RES, R_SCR, 0, 0));
            put(e, a64_logic_reg(0, 1, 0, R_F2, R_F2, R_SCR, 0, 0));
            put(e, a64_lsl(R_RES, R_RES, 1));
            break;
        case SH_ROL:
            put(e, a64_ubfx(R_F1, R_RES, w - 1, 1));
            put(e, a64_lsl(R_RES, R_RES, 1));
            put(e, a64_logic_reg(0, 1, 0, R_RES, R_RES, R_F1, 0, 0));
            break;
        case SH_ROXL:
            put(e, a64_mov(R_SCR, R_F1));
            put(e, a64_ubfx(R_F1, R_RES, w - 1, 1));
            put(e, a64_lsl(R_RES, R_RES, 1));
            put(e, a64_logic_reg(0, 1, 0, R_RES, R_RES, R_SCR, 0, 0));
            break;
        case SH_LSR:
            put(e, a64_ubfx(R_F1, R_RES, 0, 1));
            put(e, a64_lsr(R_RES, R_RES, 1));
            break;
        case SH_ASR:
            put(e, a64_ubfx(R_F1, R_RES, 0, 1));
            put(e, a64_ubfx(R_SCR, R_RES, w - 1, 1));
            put(e, a64_lsr(R_RES, R_RES, 1));
            put(e, a64_bfi(R_RES, R_SCR, w - 1, 1));
            break;
        case SH_ROR:
            put(e, a64_ubfx(R_F1, R_RES, 0, 1));
            put(e, a64_lsr(R_RES, R_RES, 1));
            put(e, a64_bfi(R_RES, R_F1, w - 1, 1));
            break;
        default:
            put(e, a64_mov(R_SCR, R_F1));
            put(e, a64_ubfx(R_F1, R_RES, 0, 1));
            put(e, a64_lsr(R_RES, R_RES, 1));
            put(e, a64_bfi(R_RES, R_SCR, w - 1, 1));
            break;
        }
        put(e, a64_addsub_imm(0, 1, 1, R_SRC, R_SRC, 1, 0));
        put(e, a64_bcond(A64_NE, (int32_t)loop_top - (int32_t)e->n));
        if ((need & HJF_X) && in->op != SH_ROL && in->op != SH_ROR)
            put(e, a64_bfi(R_FLAGS, R_F1, 4, 1));
        patch(e, br_zero, e->n);
        if (need & HJF_NZVC)
        {
            if (in->size == 4)
                put(e, a64_tst(R_RES, R_RES));
            else
            {
                put(e, a64_lsl(R_SCR, R_RES, shift));
                put(e, a64_tst(R_SCR, R_SCR));
            }
            put(e, a64_mrs_nzcv(R_SCR));
            put(e, a64_lsr(R_SCR, R_SCR, 28));
            put(e, a64_bfi(R_SCR, R_F1, 1, 1));
            if (in->op == SH_ASL)
            {
                put(e, a64_ubfx(R_F2, R_F2, w - 1, 1));
                put(e, a64_bfi(R_SCR, R_F2, 0, 1));
            }
            put(e, a64_bfi(R_FLAGS, R_SCR, 0, 4));
        }
        if (in->dst.mode == EA_DN)
            emit_insert(e, dn, R_RES, in->size);
        else
        {
            put(e, a64_mov(R_VAL, R_RES));
            emit_store(t, SLOW_W16, areg, &in->dst, 2);
            emit_post(t, &in->dst, 2);
        }
    }
}

static void emit_movem(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int r, an = REG_A(in->src.reg), step = in->size;
    int rkind = read_kind(step), wkind = write_kind(step);

    if (in->count == 0 && in->src.mode == EA_PRE)
    {
        for (r = 15; r >= 0; r--)
            if (in->mask & (1u << r))
            {
                put(e, a64_addsub_imm(0, 1, 0, an, an, (uint32_t)step, 0));
                put(e, a64_mov(R_VAL, r));
                if ((in->mask & ((1u << r) - 1u)) == 0)
                    emit_store(t, wkind, an, NULL, step);
                else
                    emit_access(t, wkind, an);
            }
        return;
    }
    if (in->count == 1 && in->src.mode == EA_POST)
    {
        for (r = 0; r < 16; r++)
            if (in->mask & (1u << r))
            {
                emit_access(t, rkind, an);
                put(e, a64_addsub_imm(0, 0, 0, an, an, (uint32_t)step, 0));
                put(e, step == 2 ? a64_sxth(r, R_VAL) : a64_mov(r, R_VAL));
            }
        return;
    }
    put(e, a64_mov(R_RES, emit_address(t, &in->src, step)));
    for (r = 0; r < 16; r++)
        if (in->mask & (1u << r))
        {
            if (in->count == 0)
            {
                put(e, a64_mov(R_VAL, r));
                if (r == 15 || (in->mask >> (r + 1)) == 0)
                    emit_store(t, wkind, R_RES, NULL, step);
                else
                    emit_access(t, wkind, R_RES);
            }
            else
            {
                emit_access(t, rkind, R_RES);
                put(e, step == 2 ? a64_sxth(r, R_VAL) : a64_mov(r, R_VAL));
            }
            put(e, a64_addsub_imm(0, 0, 0, R_RES, R_RES, (uint32_t)step, 0));
        }
}


static void emit_ccr_to_flags(struct HJEmit *e, int src)
{
    put(e, a64_logic_const(0, R_F1, src, 0x1C));
    put(e, a64_ubfx(R_F2, src, 0, 1));
    put(e, a64_logic_reg(0, 1, 0, R_F1, R_F1, R_F2, 0, 1));
    put(e, a64_ubfx(R_F2, src, 1, 1));
    put(e, a64_logic_reg(0, 1, 0, R_FLAGS, R_F1, R_F2, 0, 0));
}

static void emit_insn(struct HJTrans *t, const struct HJInsn *in)
{
    struct HJEmit *e = &t->e;
    int v, an, size = in->size;
    unsigned br, br2;

    t->in = in;
    switch (in->kind)
    {
    case K_NOP:
        break;
    case K_MOVEQ:
        emit_mov32(e, REG_D(in->dst.reg), in->src.value);
        if (in->need)
            emit_flags_const(e, in->src.value == 0 ? HJF_Z : (in->src.value >> 31) ? HJF_N : 0);
        break;
    case K_MOVE:
        if (in->src.mode == EA_IMM && in->dst.mode == EA_DN && size == 4)
        {
            emit_mov32(e, REG_D(in->dst.reg), in->src.value);
            if (in->need)
                emit_flags_const(e, in->src.value == 0 ? HJF_Z : (in->src.value >> 31) ? HJF_N : 0);
            break;
        }
        v = emit_read(t, &in->src, size);
        if (in->src.mode == EA_AN && (in->dst.mode == EA_PRE || in->dst.mode == EA_POST) &&
            in->dst.reg == in->src.reg)
        {
            put(e, a64_mov(R_SRC, v));
            v = R_SRC;
        }
        if (in->need)
            emit_flags_logic(e, v, size);
        emit_write(t, &in->dst, size, v);
        break;
    case K_MOVEA:
        v = emit_read(t, &in->src, size);
        an = REG_A(in->dst.reg);
        put(e, size == 2 ? a64_sxth(an, v) : a64_mov(an, v));
        break;
    case K_LEA:
        an = emit_address(t, &in->src, 4);
        if (an != REG_A(in->dst.reg))
            put(e, a64_mov(REG_A(in->dst.reg), an));
        break;
    case K_PEA:
        an = emit_address(t, &in->src, 4);
        put(e, a64_mov(R_RES, an));
        put(e, a64_addsub_imm(0, 1, 0, REG_A(7), REG_A(7), 4, 0));
        put(e, a64_mov(R_VAL, R_RES));
        emit_store(t, SLOW_W32, REG_A(7), NULL, 4);
        break;
    case K_LINK:
    {
        struct HJStub *s;

        put(e, a64_addsub_imm(0, 1, 0, REG_A(7), REG_A(7), 4, 0));
        put(e, a64_mov(R_VAL, REG_A(in->dst.reg)));
        s = emit_access(t, SLOW_W32, REG_A(7));
        if (s && t->can_yield)
        {
            s->yield_mode = HJ_YIELD_LINK;
            s->dst_reg = (int8_t)in->dst.reg;
            s->disp = in->src.disp;
            s->next_pc = in->next;
        }
        if (in->dst.reg != 7)
            put(e, a64_mov(REG_A(in->dst.reg), REG_A(7)));
        emit_add_const(e, REG_A(7), REG_A(7), in->src.disp);
        break;
    }
    case K_UNLK:
        if (in->dst.reg != 7)
            put(e, a64_mov(REG_A(7), REG_A(in->dst.reg)));
        emit_access(t, SLOW_R32, REG_A(7));
        if (in->dst.reg != 7)
            put(e, a64_addsub_imm(0, 0, 0, REG_A(7), REG_A(7), 4, 0));
        put(e, a64_mov(REG_A(in->dst.reg), R_VAL));
        break;
    case K_EXG:
        if (in->src.reg != in->dst.reg)
        {
            put(e, a64_mov(R_SCR, in->src.reg));
            put(e, a64_mov(in->src.reg, in->dst.reg));
            put(e, a64_mov(in->dst.reg, R_SCR));
        }
        break;
    case K_CMPM:
    {
        int ay = REG_A(in->src.reg), ax = REG_A(in->dst.reg);

        emit_access(t, read_kind(size), ay);
        put(e, a64_addsub_imm(0, 0, 0, ay, ay, (uint32_t)step_of(size, in->src.reg), 0));
        put(e, a64_mov(R_SRC, R_VAL));
        emit_access(t, read_kind(size), ax);
        put(e, a64_addsub_imm(0, 0, 0, ax, ax, (uint32_t)step_of(size, in->dst.reg), 0));
        emit_alu(t, OP_CMP, size, R_VAL, R_SRC, ZR, in->need);
        break;
    }
    case K_ALU:
        v = emit_read(t, &in->src, size);
        emit_alu(t, in->op, size, REG_D(in->dst.reg), v, REG_D(in->dst.reg), in->need);
        break;
    case K_ALUM:
        if (in->dst.mode == EA_DN)
            emit_alu(t, in->op, size, REG_D(in->dst.reg), REG_D(in->src.reg), REG_D(in->dst.reg), in->need);
        else
            emit_rmw(t, in, in->op, REG_D(in->src.reg));
        break;
    case K_ALUI:
        emit_mov32(e, R_SRC, in->src.value);
        if (in->dst.mode == EA_DN)
            emit_alu(t, in->op, size, REG_D(in->dst.reg), R_SRC, REG_D(in->dst.reg), in->need);
        else
            emit_rmw(t, in, in->op, R_SRC);
        break;
    case K_QUICK:
        if (in->dst.mode == EA_AN)
        {
            an = REG_A(in->dst.reg);
            put(e, a64_addsub_imm(0, in->op == OP_SUB, 0, an, an, in->count, 0));
            break;
        }
        emit_mov32(e, R_SRC, in->count);
        if (in->dst.mode == EA_DN)
            emit_alu(t, in->op, size, REG_D(in->dst.reg), R_SRC, REG_D(in->dst.reg), in->need);
        else
            emit_rmw(t, in, in->op, R_SRC);
        break;
    case K_ADDX:
        emit_addx(t, in);
        break;
    case K_MULW:
        v = emit_read(t, &in->src, 2);
        an = REG_D(in->dst.reg);
        put(e, in->op ? a64_sxth(R_SCR, v) : a64_uxth(R_SCR, v));
        put(e, in->op ? a64_sxth(R_F1, an) : a64_uxth(R_F1, an));
        put(e, a64_mul(an, R_SCR, R_F1));
        if (in->need)
            emit_flags_logic(e, an, 4);
        break;
    case K_MULL:
        emit_mull(t, in);
        break;
    case K_DIVW:
        emit_divw(t, in);
        break;
    case K_DIVL:
        emit_divl(t, in);
        break;
    case K_BIT:
        emit_bit(t, in);
        break;
    case K_BF:
        emit_bf(t, in);
        break;
    case K_CAS:
        emit_cas(t, in);
        break;
    case K_MOVEP:
        emit_movep(t, in);
        break;
    case K_TAS:
        if (in->dst.mode == EA_DN)
        {
            int dn = REG_D(in->dst.reg);

            if (in->need)
                emit_flags_logic(e, dn, 1);
            put(e, a64_logic_const(1, dn, dn, 0x80u));
            break;
        }
        an = emit_address(t, &in->dst, 1);
        emit_access(t, SLOW_R8, an);
        if (in->need)
            emit_flags_logic(e, R_VAL, 1);
        put(e, a64_logic_const(1, R_VAL, R_VAL, 0x80u));
        emit_store(t, SLOW_W8, an, &in->dst, 1);
        emit_post(t, &in->dst, 1);
        break;
    case K_ALUA:
        v = emit_read(t, &in->src, size);
        if (size == 2)
        {
            put(e, a64_sxth(R_SRC, v));
            v = R_SRC;
        }
        an = REG_A(in->dst.reg);
        if (in->op == OP_CMP)
        {
            put(e, a64_addsub_reg(0, 1, in->need != 0, ZR, an, v, 0, 0));
            emit_flags_arith(e, 1, in->need & HJF_NZVC);
        }
        else
            put(e, a64_addsub_reg(0, in->op == OP_SUB, 0, an, an, v, 0, 0));
        break;
    case K_CLR:
        if (in->dst.mode == EA_DN)
        {
            int dn = REG_D(in->dst.reg);

            if (size == 4)
                put(e, a64_mov(dn, ZR));
            else
                put(e, a64_logic_const(0, dn, dn, size == 2 ? 0xFFFF0000u : 0xFFFFFF00u));
        }
        else
            emit_write(t, &in->dst, size, ZR);
        if (in->need)
            emit_flags_const(e, HJF_Z);
        break;
    case K_TST:
        v = emit_read(t, &in->dst, size);
        if (in->need)
            emit_flags_logic(e, v, size);
        break;
    case K_NEG:
    case K_NOT:
    {
        int dn = in->dst.mode == EA_DN ? REG_D(in->dst.reg) : -1;
        int areg = -1, val;

        if (dn < 0)
        {
            areg = emit_address(t, &in->dst, size);
            emit_access(t, read_kind(size), areg);
            val = R_VAL;
        }
        else
            val = dn;
        if (in->kind == K_NEG)
            emit_alu(t, OP_SUB, size, ZR, val, dn < 0 ? R_RES : dn, in->need);
        else
        {
            put(e, a64_logic_reg(0, 1, 1, R_SCR, ZR, val, 0, 0));
            if (in->need)
                emit_flags_logic(e, R_SCR, size);
            emit_insert(e, dn < 0 ? R_RES : dn, R_SCR, dn < 0 ? 4 : size);
        }
        if (dn < 0)
        {
            put(e, a64_mov(R_VAL, R_RES));
            emit_store(t, write_kind(size), areg, &in->dst, size);
            emit_post(t, &in->dst, size);
        }
        break;
    }
    case K_SWAP:
        put(e, a64_ror(REG_D(in->dst.reg), REG_D(in->dst.reg), 16));
        if (in->need)
            emit_flags_logic(e, REG_D(in->dst.reg), 4);
        break;
    case K_EXTW:
        put(e, a64_sxtb(R_SCR, REG_D(in->dst.reg)));
        put(e, a64_bfi(REG_D(in->dst.reg), R_SCR, 0, 16));
        if (in->need)
            emit_flags_logic(e, R_SCR, 4);
        break;
    case K_EXTL:
        put(e, a64_sxth(REG_D(in->dst.reg), REG_D(in->dst.reg)));
        if (in->need)
            emit_flags_logic(e, REG_D(in->dst.reg), 4);
        break;
    case K_EXTBL:
        put(e, a64_sxtb(REG_D(in->dst.reg), REG_D(in->dst.reg)));
        if (in->need)
            emit_flags_logic(e, REG_D(in->dst.reg), 4);
        break;
    case K_SHIFT:
        emit_shift(t, in);
        break;
    case K_SCC:
        br = emit_cond_branch(e, in->cond);
        put(e, a64_mov(R_RES, ZR));
        br2 = e->n;
        put(e, a64_b(0));
        if (br != ~0u)
            patch(e, br, e->n);
        emit_mov32(e, R_RES, 0xFF);
        patch(e, br2, e->n);
        emit_write(t, &in->dst, 1, R_RES);
        break;
    case K_MOVEFROMSR:
    case K_MOVEFROMCCR:
        put(e, a64_logic_const(0, R_F1, R_FLAGS, 0x1C));
        put(e, a64_ubfx(R_F2, R_FLAGS, 1, 1));
        put(e, a64_logic_reg(0, 1, 0, R_F1, R_F1, R_F2, 0, 0));
        put(e, a64_ubfx(R_F2, R_FLAGS, 0, 1));
        put(e, a64_logic_reg(0, 1, 0, R_RES, R_F1, R_F2, 0, 1));
        if (in->kind == K_MOVEFROMSR)
        {
            put(e, a64_ldst_uimm(2, 1, R_F2, R_STATE, ST_SRHI));
            put(e, a64_logic_reg(0, 1, 0, R_RES, R_RES, R_F2, 0, 8));
        }
        emit_write(t, &in->dst, 2, R_RES);
        break;
    case K_MOVETOSR:
    case K_MOVETOCCR:
        v = emit_read(t, &in->src, 2);
        if (in->kind == K_MOVETOSR)
        {
            put(e, a64_ubfx(R_F1, v, 8, 8));
            put(e, a64_logic_const(0, R_F1, R_F1, ~0x08u));   /* no SR bit 11 */
            put(e, a64_ldst_uimm(2, 0, R_F1, R_STATE, ST_SRHI));
        }
        emit_ccr_to_flags(e, v);
        break;
    case K_LOGICSR:
    {
        int opc = in->op == OP_AND ? 0 : in->op == OP_OR ? 1 : 2;
        uint32_t fmask = swap_cv(in->src.value & 0x1Fu);

        emit_mov32(e, R_F1, fmask);
        put(e, a64_logic_reg(0, opc, 0, R_FLAGS, R_FLAGS, R_F1, 0, 0));
        if (size == 2)
        {
            uint32_t smask = (in->src.value >> 8) & 0xF7u;

            put(e, a64_ldst_uimm(2, 1, R_F1, R_STATE, ST_SRHI));
            emit_mov32(e, R_F2, smask);
            put(e, a64_logic_reg(0, opc, 0, R_F1, R_F1, R_F2, 0, 0));
            put(e, a64_logic_const(0, R_F1, R_F1, ~0x08u));
            put(e, a64_ldst_uimm(2, 0, R_F1, R_STATE, ST_SRHI));
        }
        break;
    }
    case K_MOVEM:
        emit_movem(t, in);
        break;
    case K_BCC:
        if (in->cond == 0)
        {
            emit_exit_to(t, in->target);
            break;
        }
        br = emit_cond_branch(e, in->cond);
        emit_exit_to(t, in->next);
        if (br != ~0u)
        {
            patch(e, br, e->n);
            emit_exit_to(t, in->target);
        }
        break;
    case K_BSR:
        emit_push(t, in->next);
        emit_exit_to(t, in->target);
        break;
    case K_DBCC:
    {
        int dn = REG_D(in->dst.reg);

        br = emit_cond_branch(e, in->cond);
        put(e, a64_logic_const(3, ZR, dn, 0xFFFF));
        put(e, a64_addsub_imm(0, 1, 0, R_F1, dn, 1, 0));
        put(e, a64_bfi(dn, R_F1, 0, 16));
        br2 = e->n;
        put(e, a64_bcond(A64_EQ, 0));
        emit_exit_to(t, in->target);
        if (br != ~0u)
            patch(e, br, e->n);
        patch(e, br2, e->n);
        emit_exit_to(t, in->next);
        break;
    }
    case K_JSR:
    case K_JMP:
        if (in->src.mode == EA_ABS || in->src.mode == EA_PCDISP)
        {
            if (in->kind == K_JSR)
                emit_push(t, in->next);
            emit_exit_to(t, in->src.value);
            break;
        }
        put(e, a64_mov(R_RES, emit_address(t, &in->src, 4)));
        if (in->kind == K_JSR)
            emit_push(t, in->next);
        put(e, a64_mov(R_ADDR, R_RES));
        emit_glue_jump(t, t->g_lookup);
        break;
    case K_RTS:
        emit_access(t, SLOW_R32, REG_A(7));
        put(e, a64_addsub_imm(0, 0, 0, REG_A(7), REG_A(7), 4, 0));
        put(e, a64_mov(R_ADDR, R_VAL));
        emit_glue_jump(t, t->g_lookup);
        break;
    case K_RTR:
        emit_access(t, SLOW_R16, REG_A(7));
        put(e, a64_addsub_imm(0, 0, 0, REG_A(7), REG_A(7), 2, 0));
        emit_ccr_to_flags(e, R_VAL);
        emit_access(t, SLOW_R32, REG_A(7));
        put(e, a64_addsub_imm(0, 0, 0, REG_A(7), REG_A(7), 4, 0));
        put(e, a64_mov(R_ADDR, R_VAL));
        emit_glue_jump(t, t->g_lookup);
        break;
    case K_RTD:
        emit_access(t, SLOW_R32, REG_A(7));
        emit_add_const(e, REG_A(7), REG_A(7), 4 + in->src.disp);
        put(e, a64_mov(R_ADDR, R_VAL));
        emit_glue_jump(t, t->g_lookup);
        break;
    case K_LINEA:
        emit_exit_reason(t, in->pc, HJ_EXIT_LINEA);
        break;
    default:
        emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
        break;
    }
}

/* ------------------------------------------------------------------
   Glue
   ------------------------------------------------------------------ */

static void glue_regs(struct HJEmit *e, int load)
{
    int i;

    for (i = 0; i < 16; i += 2)
        put(e, a64_ldstp(0, load, 2, i, i + 1, R_STATE, 4 * i));
}

static void emit_glue(struct HJGlue *g, struct HJEmit *e)
{
    unsigned abort_at, i;
    uintptr_t common;

    /* enter(state, entry) */
    g->enter = e->origin + 4u * e->n;
    put(e, a64_ldstp(1, 0, 3, 29, 30, SP, -96));
    put(e, a64_addsub_imm(1, 0, 0, 29, SP, 0, 0));
    for (i = 0; i < 5; i++)
        put(e, a64_ldstp(1, 0, 2, 19 + 2 * i, 20 + 2 * i, SP, 16 + 16 * (int)i));
    put(e, a64_mov64(R_STATE, 0));
    put(e, a64_mov64(R_VAL, 1));
    put(e, a64_ldst_uimm(3, 1, R_MEM, R_STATE, ST_MEM));
    put(e, a64_ldst_uimm(2, 1, R_FLAGS, R_STATE, ST_FLAGS));
    put(e, a64_ldst_uimm(2, 1, R_LIMIT, R_STATE, ST_LIMIT));
    put(e, a64_ldst_uimm(2, 1, R_BUDGET, R_STATE, ST_BUDGET));
    glue_regs(e, 1);
    put(e, a64_br(R_VAL));

    /* exit: w16 = next PC, w17 = reason */
    g->exit = e->origin + 4u * e->n;
    put(e, a64_ldst_uimm(2, 0, R_ADDR, R_STATE, ST_PC));
    glue_regs(e, 0);
    put(e, a64_ldst_uimm(2, 0, R_FLAGS, R_STATE, ST_FLAGS));
    put(e, a64_mov(0, R_VAL));
    for (i = 0; i < 5; i++)
        put(e, a64_ldstp(1, 1, 2, 19 + 2 * i, 20 + 2 * i, SP, 16 + 16 * (int)i));
    put(e, a64_ldstp(1, 1, 1, 29, 30, SP, 96));
    put(e, A64_RET);

    g->budget = e->origin + 4u * e->n;
    emit_mov32(e, R_VAL, HJ_EXIT_BUDGET);
    put(e, a64_b(words_to(e, g->exit)));

    /* lookup: w16 = guest PC. The block ended at an address it does not
       continue at by itself: back to the run loop, which finds or
       translates the block there. With a slice budget of 1
       (mj_tr_cpu_create) every block ends its slice here or at its back
       edge, so the run loop sees each block and counts its instructions. */
    g->lookup = e->origin + 4u * e->n;
    put(e, a64_addsub_imm(0, 1, 1, R_BUDGET, R_BUDGET, 1, 0));
    put(e, a64_bcond(A64_EQ, words_to(e, g->budget)));
    emit_mov32(e, R_VAL, HJ_EXIT_LOOKUP);
    put(e, a64_b(words_to(e, g->exit)));

    /* slow access: w16 address (kept), w17 value, w25 kind, w27 guest PC */
    common = e->origin + 4u * e->n;
    put(e, a64_ldstp(1, 0, 3, 29, 30, SP, -32));
    put(e, a64_addsub_imm(1, 0, 0, 29, SP, 0, 0));
    put(e, a64_ldst_uimm(3, 0, R_ADDR, SP, 16));
    put(e, a64_ldst_uimm(3, 0, R_SRC, SP, 24));
    glue_regs(e, 0);
    put(e, a64_mov64(0, R_STATE));
    put(e, a64_mov(1, R_ADDR));
    put(e, a64_mov(2, R_VAL));
    put(e, a64_mov(3, R_SCR));
    put(e, a64_mov(4, R_F2));
    put(e, a64_ldst_uimm(3, 1, R_ADDR, R_STATE, ST_SLOW));
    put(e, a64_blr(R_ADDR));
    put(e, a64_mov(R_VAL, 0));
    glue_regs(e, 1);
    put(e, a64_ldst_uimm(2, 1, R_LIMIT, R_STATE, ST_LIMIT));
    put(e, a64_ldst_uimm(2, 1, R_ADDR, R_STATE, ST_ABORT));
    abort_at = e->n;
    put(e, a64_cbz(0, 1, R_ADDR, 0));
    put(e, a64_ldst_uimm(3, 1, R_ADDR, SP, 16));
    put(e, a64_ldst_uimm(3, 1, R_SRC, SP, 24));
    put(e, a64_ldstp(1, 1, 1, 29, 30, SP, 32));
    put(e, A64_RET);
    patch(e, abort_at, e->n);
    put(e, a64_ldstp(1, 1, 1, 29, 30, SP, 32));
    put(e, a64_mov(R_ADDR, R_F2));   /* the PC of the access the host stopped */
    emit_mov32(e, R_VAL, HJ_EXIT_ABORT);
    put(e, a64_b(words_to(e, g->exit)));
    for (i = 0; i < SLOW_KINDS; i++)
    {
        g->slow[i] = e->origin + 4u * e->n;
        emit_mov32(e, R_SCR, i);
        put(e, a64_b(words_to(e, common)));
    }
}

/* ------------------------------------------------------------------
   The interface with the core (m68kjit_backend.h)
   ------------------------------------------------------------------ */

int hjb_runs(void)
{
    return HJ_RUNS;
}

size_t hjb_trans_bytes(void)
{
    return sizeof(struct HJTrans);
}

size_t hjb_glue(void *trans, uint8_t *buf, size_t cap, uintptr_t origin, struct HJGlue *g)
{
    struct HJEmit e;

    (void)trans;
    memset(&e, 0, sizeof(e));
    e.buf = (uint32_t *)(void *)buf;
    e.cap = (unsigned)(cap / 4u);
    e.origin = origin;
    emit_glue(g, &e);
    return e.bad ? 0 : 4u * e.n;
}

size_t hjb_block(void *trans, const struct HJGlue *g, const struct HJInsn *in, unsigned n,
                 uint32_t start, uint8_t *buf, size_t cap, uintptr_t origin)
{
    struct HJTrans *t = trans;
    unsigned i;

    memset(&t->e, 0, sizeof(t->e));
    t->e.buf = (uint32_t *)(void *)buf;
    t->e.cap = (unsigned)(cap / 4u);
    t->e.origin = origin;
    t->g_exit = g->exit;
    t->g_lookup = g->lookup;
    t->g_budget = g->budget;
    memcpy(t->g_slow, g->slow, sizeof(t->g_slow));
    t->library_mode = 1;
    t->start = start;
    t->nstub = 0;
    for (i = 0; i < n; i++)
    {
        t->can_yield = (uint8_t)(i + 1 < n && in[i + 1].kind != K_LINEA &&
                                 in[i + 1].kind != K_FAULT);
        emit_insn(t, &in[i]);
    }
    if (!is_terminator(in[n - 1].kind))
        emit_exit_to(t, in[n - 1].next);
    emit_stubs(t);
    return t->e.bad ? 0 : 4u * t->e.n;
}

/* The core runs a block after code memory was published; this core may
   have fetched its old contents. */
void hjb_sync(void)
{
#if HJ_RUNS
    __asm__ __volatile__("isb" ::: "memory");
#endif
}

#ifdef M68KJIT_TEST_SEAMS
/* For the host checks. Words that clang assembled from the same text
   (Apple clang 21, -arch arm64): every encoder and alias above, with
   negative offsets, shifted operands, bitmask immediates and branches both
   ways. */
int hjb_encoder_self_test(char *message, unsigned long size)
{
    const struct { uint32_t want, got; const char *text; } enc[] =
    {
        { 0x113ffc41, a64_addsub_imm(0, 0, 0, 1, 2, 4095, 0), "add w1, w2, #4095" },
        { 0x51000483, a64_addsub_imm(0, 1, 0, 3, 4, 1, 0), "sub w3, w4, #1" },
        { 0x31001cc5, a64_addsub_imm(0, 0, 1, 5, 6, 7, 0), "adds w5, w6, #7" },
        { 0x710006d6, a64_addsub_imm(0, 1, 1, 22, 22, 1, 0), "subs w22, w22, #1" },
        { 0x910003fd, a64_addsub_imm(1, 0, 0, 29, SP, 0, 0), "add x29, sp, #0" },
        { 0x5177fe19, a64_addsub_imm(0, 1, 0, 25, 16, 0xDFF, 1), "sub w25, w16, #0xdff, lsl #12" },
        { 0x5177fd11, a64_addsub_imm(0, 1, 0, 17, 8, 0xDFF, 1), "sub w17, w8, #0xdff, lsl #12" },
        { 0x11001108, a64_addsub_imm(0, 0, 0, 8, 8, 4, 0), "add w8, w8, #4" },
        { 0x11000a31, a64_addsub_imm(0, 0, 0, 17, 17, 2, 0), "add w17, w17, #2" },
        { 0x7120063f, a64_addsub_imm(0, 1, 1, ZR, 17, 0x801, 0), "cmp w17, #0x801" },
        { 0x0b030041, a64_addsub_reg(0, 0, 0, 1, 2, 3, 0, 0), "add w1, w2, w3" },
        { 0x4b0600a4, a64_addsub_reg(0, 1, 0, 4, 5, 6, 0, 0), "sub w4, w5, w6" },
        { 0x2b116339, a64_addsub_reg(0, 0, 1, 25, 25, 17, 0, 24), "adds w25, w25, w17, lsl #24" },
        { 0x6b03433f, a64_addsub_reg(0, 1, 1, ZR, 25, 3, 0, 16), "subs wzr, w25, w3, lsl #16" },
        { 0x6b18011f, a64_cmp(8, 24), "cmp w8, w24" },
        { 0xeb10033f, a64_addsub_reg(1, 1, 1, ZR, 25, 16, 0, 0), "cmp x25, x16" },
        { 0x8b191231, a64_addsub_reg(1, 0, 0, 17, 17, 25, 0, 4), "add x17, x17, x25, lsl #4" },
        { 0x0b190910, a64_addsub_reg(0, 0, 0, 16, 8, 25, 0, 2), "add w16, w8, w25, lsl #2" },
        { 0x4b0343f9, a64_addsub_reg(0, 1, 0, 25, ZR, 3, 0, 16), "neg w25, w3, lsl #16" },
        { 0x6b1103fc, a64_addsub_reg(0, 1, 1, 28, ZR, 17, 0, 0), "negs w28, w17" },
        { 0x0a030041, a64_logic_reg(0, 0, 0, 1, 2, 3, 0, 0), "and w1, w2, w3" },
        { 0x2a0203e1, a64_mov(1, 2), "mov w1, w2" },
        { 0x2a1f03f1, a64_mov(17, ZR), "mov w17, wzr" },
        { 0x4a550eba, a64_logic_reg(0, 2, 0, 26, 21, 21, 1, 3), "eor w26, w21, w21, lsr #3" },
        { 0x2a550b5a, a64_logic_reg(0, 1, 0, 26, 26, 21, 1, 2), "orr w26, w26, w21, lsr #2" },
        { 0x6a03007f, a64_tst(3, 3), "tst w3, w3" },
        { 0x6a0600a4, a64_logic_reg(0, 3, 0, 4, 5, 6, 0, 0), "ands w4, w5, w6" },
        { 0x2a3103f9, a64_logic_reg(0, 1, 1, 25, ZR, 17, 0, 0), "mvn w25, w17" },
        { 0xaa0003f3, a64_mov64(19, 0), "mov x19, x0" },
        { 0xaa0103f1, a64_mov64(17, 1), "mov x17, x1" },
        { 0x2a1b075a, a64_logic_reg(0, 1, 0, 26, 26, 27, 0, 1), "orr w26, w26, w27, lsl #1" },
        { 0x2a1b235c, a64_logic_reg(0, 1, 0, 28, 26, 27, 0, 8), "orr w28, w26, w27, lsl #8" },
        { 0x2a1b0355, a64_logic_reg(0, 1, 0, 21, 26, 27, 0, 0), "orr w21, w26, w27" },
        { 0x121c02b5, a64_logic_const(0, 21, 21, 0x10), "and w21, w21, #0x10" },
        { 0x321d02b5, a64_logic_const(1, 21, 21, 0x8), "orr w21, w21, #0x8" },
        { 0x321e02b5, a64_logic_const(1, 21, 21, 0x4), "orr w21, w21, #0x4" },
        { 0x521f035a, a64_logic_const(2, 26, 26, 0x2), "eor w26, w26, #0x2" },
        { 0x721f06bf, a64_logic_const(3, ZR, 21, 0x6), "tst w21, #0x6" },
        { 0x72003c7f, a64_logic_const(3, ZR, 3, 0xFFFF), "tst w3, #0xffff" },
        { 0x12103c63, a64_logic_const(0, 3, 3, 0xFFFF0000u), "and w3, w3, #0xffff0000" },
        { 0x12185c63, a64_logic_const(0, 3, 3, 0xFFFFFF00u), "and w3, w3, #0xffffff00" },
        { 0x121e0a3a, a64_logic_const(0, 26, 17, 0x1C), "and w26, w17, #0x1c" },
        { 0x121c7b5a, a64_logic_const(0, 26, 26, ~0x08u), "and w26, w26, #0xfffffff7" },
        { 0x32089fe1, a64_logic_const(1, 1, ZR, 0xFF00FF00u), "orr w1, wzr, #0xff00ff00" },
        { 0x3200f3e1, a64_logic_const(1, 1, ZR, 0x55555555u), "orr w1, wzr, #0x55555555" },
        { 0x12010442, a64_logic_const(0, 2, 2, 0x80000001u), "and w2, w2, #0x80000001" },
        { 0x52824681, a64_movw(0, 2, 1, 0x1234, 0), "movz w1, #0x1234" },
        { 0x52a24681, a64_movw(0, 2, 1, 0x1234, 1), "movz w1, #0x1234, lsl #16" },
        { 0x12824681, a64_movw(0, 0, 1, 0x1234, 0), "movn w1, #0x1234" },
        { 0x12aacf02, a64_movw(0, 0, 2, 0x5678, 1), "movn w2, #0x5678, lsl #16" },
        { 0x72b579a3, a64_movw(0, 3, 3, 0xABCD, 1), "movk w3, #0xabcd, lsl #16" },
        { 0x529ffff6, a64_movw(0, 2, 22, 0xFFFF, 0), "movz w22, #0xffff" },
        { 0x53081c41, a64_lsl(1, 2, 24), "lsl w1, w2, #24" },
        { 0x531f7800, a64_lsl(0, 0, 1), "lsl w0, w0, #1" },
        { 0x53103ffa, a64_lsl(26, ZR, 16), "lsl w26, wzr, #16" },
        { 0x531c7f5a, a64_lsr(26, 26, 28), "lsr w26, w26, #28" },
        { 0x53087c00, a64_lsr(0, 0, 8), "lsr w0, w0, #8" },
        { 0x53017e31, a64_lsr(17, 17, 1), "lsr w17, w17, #1" },
        { 0x13037c41, a64_asr(1, 2, 3), "asr w1, w2, #3" },
        { 0x531f7c7b, a64_ubfx(27, 3, 31, 1), "ubfx w27, w3, #31, #1" },
        { 0x5300007b, a64_ubfx(27, 3, 0, 1), "ubfx w27, w3, #0, #1" },
        { 0x53083e3a, a64_ubfx(26, 17, 8, 8), "ubfx w26, w17, #8, #8" },
        { 0xd3413219, a64_bitfield(1, 2, 25, 16, 1, 12), "ubfx x25, x16, #1, #12" },
        { 0x33000f55, a64_bfi(21, 26, 0, 4), "bfi w21, w26, #0, #4" },
        { 0x331c0375, a64_bfi(21, 27, 4, 1), "bfi w21, w27, #4, #1" },
        { 0x331f037a, a64_bfi(26, 27, 1, 1), "bfi w26, w27, #1, #1" },
        { 0x33003f23, a64_bfi(3, 25, 0, 16), "bfi w3, w25, #0, #16" },
        { 0x33001f23, a64_bfi(3, 25, 0, 8), "bfi w3, w25, #0, #8" },
        { 0x13001c79, a64_sxtb(25, 3), "sxtb w25, w3" },
        { 0x13003ee8, a64_sxth(8, 23), "sxth w8, w23" },
        { 0x53001c7c, a64_uxtb(28, 3), "uxtb w28, w3" },
        { 0x53003e3c, a64_uxth(28, 17), "uxth w28, w17" },
        { 0x93407c1b, a64_bitfield(1, 0, 27, 0, 0, 31), "sxtw x27, w0" },
        { 0xd360ff3b, a64_bitfield(1, 2, 27, 25, 32, 63), "lsr x27, x25, #32" },
        { 0xd378df9c, a64_bitfield(1, 2, 28, 28, 56, 55), "lsl x28, x28, #8" },
        { 0xd348ff39, a64_bitfield(1, 2, 25, 25, 8, 63), "lsr x25, x25, #8" },
        { 0xb3607c1c, a64_bitfield(1, 1, 28, 0, 32, 31), "bfi x28, x0, #32, #32" },
        { 0x0b970e10, a64_addsub_reg(0, 0, 0, 16, 16, 23, 2, 3), "add w16, w16, w23, asr #3" },
        { 0xea19033f, a64_logic_reg(1, 3, 0, ZR, 25, 25, 0, 0), "tst x25, x25" },
        { 0x0a550b7b, a64_logic_reg(0, 0, 0, 27, 27, 21, 1, 2), "and w27, w27, w21, lsr #2" },
        { 0x0a3c0000, a64_logic_reg(0, 0, 1, 0, 0, 28, 0, 0), "bic w0, w0, w28" },
        { 0x13834063, a64_ror(3, 3, 16), "ror w3, w3, #16" },
        { 0x13837c63, a64_ror(3, 3, 31), "ror w3, w3, #31" },
        { 0x5ac00a31, a64_rev32(17, 17), "rev w17, w17" },
        { 0x5ac00639, a64_rev16(25, 17), "rev16 w25, w17" },
        { 0x5ac01339, a64_clz(25, 25), "clz w25, w25" },
        { 0x1a9a3339, a64_csel(0, 25, 25, 26, A64_LO), "csel w25, w25, w26, lo" },
        { 0x1a9f37fb, a64_cset(27, A64_HS), "cset w27, hs" },
        { 0x1a9f27fb, a64_cset(27, A64_LO), "cset w27, lo" },
        { 0x1a9f17fa, a64_cset(26, A64_EQ), "cset w26, eq" },
        { 0x1a9f07fb, a64_cset(27, A64_NE), "cset w27, ne" },
        { 0x3a020039, a64_adc_sbc(0, 0, 1, 25, 1, 2), "adcs w25, w1, w2" },
        { 0x7a020039, a64_adc_sbc(0, 1, 1, 25, 1, 2), "sbcs w25, w1, w2" },
        { 0x1ada239c, a64_lslv(28, 28, 26), "lsl w28, w28, w26" },
        { 0x1adb2799, a64_shiftv(0, 1, 25, 28, 27), "lsr w25, w28, w27" },
        { 0x1adb2b80, a64_shiftv(0, 2, 0, 28, 27), "asr w0, w28, w27" },
        { 0x1ad92c1c, a64_shiftv(0, 3, 28, 0, 25), "ror w28, w0, w25" },
        { 0x9adb2339, a64_shiftv(1, 0, 25, 25, 27), "lsl x25, x25, x27" },
        { 0x9ad72739, a64_shiftv(1, 1, 25, 25, 23), "lsr x25, x25, x23" },
        { 0x1ad10819, a64_div(0, 0, 25, 0, 17), "udiv w25, w0, w17" },
        { 0x1ad10c19, a64_div(0, 1, 25, 0, 17), "sdiv w25, w0, w17" },
        { 0x9ad70b99, a64_div(1, 0, 25, 28, 23), "udiv x25, x28, x23" },
        { 0x9ad70f99, a64_div(1, 1, 25, 28, 23), "sdiv x25, x28, x23" },
        { 0x1b1a7f20, a64_mul(0, 25, 26), "mul w0, w25, w26" },
        { 0x1b11833a, a64_msub(0, 26, 25, 17, 0), "msub w26, w25, w17, w0" },
        { 0x9b17f33a, a64_msub(1, 26, 25, 23, 28), "msub x26, x25, x23, x28" },
        { 0x9b207e39, a64_smull(25, 17, 0), "smull x25, w17, w0" },
        { 0x9ba07e39, a64_umull(25, 17, 0), "umull x25, w17, w0" },
        { 0xd53b421a, a64_mrs_nzcv(26), "mrs x26, nzcv" },
        { 0xb8684a91, a64_ldst_reg(2, 1, 17, 20, 8), "ldr w17, [x20, w8, uxtw]" },
        { 0x78704a91, a64_ldst_reg(1, 1, 17, 20, 16), "ldrh w17, [x20, w16, uxtw]" },
        { 0x387c4a91, a64_ldst_reg(0, 1, 17, 20, 28), "ldrb w17, [x20, w28, uxtw]" },
        { 0xb82f4a99, a64_ldst_reg(2, 0, 25, 20, 15), "str w25, [x20, w15, uxtw]" },
        { 0x78304a99, a64_ldst_reg(1, 0, 25, 20, 16), "strh w25, [x20, w16, uxtw]" },
        { 0x38284a91, a64_ldst_reg(0, 0, 17, 20, 8), "strb w17, [x20, w8, uxtw]" },
        { 0xf9402e74, a64_ldst_uimm(3, 1, 20, 19, 88), "ldr x20, [x19, #88]" },
        { 0xb9404675, a64_ldst_uimm(2, 1, 21, 19, 68), "ldr w21, [x19, #68]" },
        { 0xb9004270, a64_ldst_uimm(2, 0, 16, 19, 64), "str w16, [x19, #64]" },
        { 0xf9000bf0, a64_ldst_uimm(3, 0, 16, SP, 16), "str x16, [sp, #16]" },
        { 0xf9403270, a64_ldst_uimm(3, 1, 16, 19, 96), "ldr x16, [x19, #96]" },
        { 0xb9404a7b, a64_ldst_uimm(2, 1, 27, 19, 72), "ldr w27, [x19, #72]" },
        { 0xb9004a7a, a64_ldst_uimm(2, 0, 26, 19, 72), "str w26, [x19, #72]" },
        { 0xa9ba7bfd, a64_ldstp(1, 0, 3, 29, 30, SP, -96), "stp x29, x30, [sp, #-96]!" },
        { 0xa8c67bfd, a64_ldstp(1, 1, 1, 29, 30, SP, 96), "ldp x29, x30, [sp], #96" },
        { 0xa90153f3, a64_ldstp(1, 0, 2, 19, 20, SP, 16), "stp x19, x20, [sp, #16]" },
        { 0xa94573fb, a64_ldstp(1, 1, 2, 27, 28, SP, 80), "ldp x27, x28, [sp, #80]" },
        { 0x29000660, a64_ldstp(0, 0, 2, 0, 1, 19, 0), "stp w0, w1, [x19]" },
        { 0x29473e6e, a64_ldstp(0, 1, 2, 14, 15, 19, 56), "ldp w14, w15, [x19, #56]" },
        { 0xa9404639, a64_ldstp(1, 1, 2, 25, 17, 17, 0), "ldp x25, x17, [x17]" },
        { 0xa9be7bfd, a64_ldstp(1, 0, 3, 29, 30, SP, -32), "stp x29, x30, [sp, #-32]!" },
        { 0xa8c27bfd, a64_ldstp(1, 1, 1, 29, 30, SP, 32), "ldp x29, x30, [sp], #32" },
        { 0x14000002, a64_b(2), "b .+8" },
        { 0x17ffffff, a64_b(-1), "b .-4" },
        { 0x94000064, a64_bl(100), "bl .+400" },
        { 0x54ffffa1, a64_bcond(A64_NE, -3), "b.ne .-12" },
        { 0x54000080, a64_bcond(A64_EQ, 4), "b.eq .+16" },
        { 0x54000208, a64_bcond(A64_HI, 16), "b.hi .+64" },
        { 0x54000063, a64_bcond(A64_LO, 3), "b.lo .+12" },
        { 0x34000111, a64_cbz(0, 0, 17, 8), "cbz w17, .+32" },
        { 0x35000070, a64_cbz(0, 1, 16, 3), "cbnz w16, .+12" },
        { 0x360800b5, a64_tbz(0, 21, 1, 5), "tbz w21, #1, .+20" },
        { 0x3707ffda, a64_tbz(1, 26, 0, -2), "tbnz w26, #0, .-8" },
        { 0x37180035, a64_tbz(1, 21, 3, 1), "tbnz w21, #3, .+4" },
        { 0xd61f0220, a64_br(17), "br x17" },
        { 0xd63f0200, a64_blr(16), "blr x16" },
        { 0xd65f03c0, A64_RET, "ret" },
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
