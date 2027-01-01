/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the portable code generator. m68kjit_vemit.c emits the
    code of every instruction the core decodes through a small set of
    operations on virtual registers, which a processor's m68kjit_backend.c
    implements before it includes that file. The x86_64 and riscv64 code
    generators share it; the AArch64 one has its own emitters.

    The operations are static functions of the including file. A backend
    defines struct VEmit's byte buffer helpers through this header and
    the operations listed below, then includes m68kjit_vemit.c.
*/

#ifndef M68KJIT_VEMIT_H
#define M68KJIT_VEMIT_H

#include "m68kjit_backend.h"

/* ------------------------------------------------------------------
   The code buffer
   ------------------------------------------------------------------ */

struct VEmit
{
    uint8_t *buf;
    unsigned n, cap;        /* bytes */
    uintptr_t origin;       /* host address of buf[0] once copied */
    int bad;                /* too long, or a branch out of range */
};

static inline void put8(struct VEmit *e, uint8_t v)
{
    if (e->n < e->cap)
        e->buf[e->n] = v;
    else
        e->bad = 1;
    e->n++;
}

static inline void put16(struct VEmit *e, uint16_t v)
{
    put8(e, (uint8_t)v);
    put8(e, (uint8_t)(v >> 8));
}

static inline void put32(struct VEmit *e, uint32_t v)
{
    put16(e, (uint16_t)v);
    put16(e, (uint16_t)(v >> 16));
}

static inline uint32_t get32(const struct VEmit *e, unsigned at)
{
    return at + 4 <= e->cap ? (uint32_t)e->buf[at] | (uint32_t)e->buf[at + 1] << 8 |
                              (uint32_t)e->buf[at + 2] << 16 | (uint32_t)e->buf[at + 3] << 24 : 0;
}

static inline void set32(struct VEmit *e, unsigned at, uint32_t v)
{
    if (at + 4 > e->cap)
    {
        e->bad = 1;
        return;
    }
    e->buf[at] = (uint8_t)v;
    e->buf[at + 1] = (uint8_t)(v >> 8);
    e->buf[at + 2] = (uint8_t)(v >> 16);
    e->buf[at + 3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------
   Virtual registers
   ------------------------------------------------------------------ */

/* 0-7 D0-D7, 8-15 A0-A7, then the temporaries of the emitters, the flags
   and a register that reads as zero. Every register holds 32 bits in the
   form the backend keeps them in; the 64-bit operations (v_*64) work on
   values that v_ext64() made 64 bits wide, and v_trunc() takes them back. */
#define VD(n) (n)
#define VA(n) (8 + (n))
enum
{
    V_ADDR = 16,    /* guest address of an access; a slow access keeps it */
    V_VAL,          /* value loaded, or to be stored; a slow access returns here */
    V_SRC,          /* source operand; a slow access keeps it */
    V_SCR,          /* scratch: an access may change it */
    V_F1,           /* flag scratch; a slow access keeps it */
    V_F2,           /* flag scratch: a slow access changes it (guest PC) */
    V_RES,          /* result kept across an access */
    V_T1,           /* the backend's own scratch: never live across an operation */
    V_FLAGS,        /* X N Z C V in bits 4..0 */
    V_ZERO,         /* reads as 0; never written */
    V_NREGS
};

/* ------------------------------------------------------------------
   Operations the backend implements
   ------------------------------------------------------------------ */

enum VOp
{
    V_ADD, V_SUB, V_AND, V_OR, V_XOR,
    V_ANDN,         /* a & ~b */
    V_SHL, V_SHR, V_SAR, V_ROR,   /* by b mod 32, or mod 64 in v_alu64 */
    V_MUL,          /* low half */
    V_DIVS, V_DIVU, V_REMS, V_REMU    /* v_alu64 only; b is never 0 */
};

/* Compare conditions, unsigned (U) and signed. */
enum VCond { VC_EQ, VC_NE, VC_LTU, VC_GEU, VC_GTU, VC_LEU, VC_LT, VC_GE, VC_GT, VC_LE };

/* An access the fast path makes inline: a load into V_VAL, a store of
   V_VAL, or a probe that only checks the access would be direct. */
enum { V_LOAD, V_STORE, V_PROBE };

/* A branch still to be patched. */
typedef unsigned VFix;
#define V_NO_FIX (~0u)

/* Positions are byte offsets in the buffer. A far branch reaches anywhere
   in the block; a near one only a few hundred bytes. */
static unsigned v_pos(const struct VEmit *e);
static VFix v_br(struct VEmit *e, int cond, int ra, int rb, int far);           /* 32 bits */
static VFix v_bri(struct VEmit *e, int cond, int ra, int32_t imm, int far);     /* 32 bits */
static VFix v_br64(struct VEmit *e, int cond, int ra, int rb, int far);
static VFix v_jmp(struct VEmit *e, int far);
static void v_patch(struct VEmit *e, VFix fix, unsigned to);
static void v_jmp_glue(struct VEmit *e, uintptr_t glue);
static void v_call_glue(struct VEmit *e, uintptr_t glue);
/* The slice budget less one; to 'to' (backwards) while it is not 0. */
static void v_budget_loop(struct VEmit *e, unsigned to);

static void v_movi(struct VEmit *e, int rd, uint32_t imm);
static void v_mov(struct VEmit *e, int rd, int rs);
static void v_alu(struct VEmit *e, int op, int rd, int ra, int rb);
static void v_alui(struct VEmit *e, int op, int rd, int ra, uint32_t imm);
enum { V_SX8, V_SX16, V_ZX8, V_ZX16 };
static void v_ext(struct VEmit *e, int kind, int rd, int rs);
static void v_setcc(struct VEmit *e, int cond, int rd, int ra, int rb);         /* 0 or 1 */
static void v_clz(struct VEmit *e, int rd, int rs);                             /* 32 for 0 */
/* The low 'size' bytes (1, 2 or 4) of rd from rs; the others stay. */
static void v_insert(struct VEmit *e, int rd, int rs, int size);
static void v_ld_state(struct VEmit *e, int rd, unsigned off);                  /* 32 bits */
static void v_st_state(struct VEmit *e, int rs, unsigned off);
/* The inline access of 'bytes' (1, 2 or 4) at the guest address in areg.
   The branches in fix[] (returned: how many) go to the slow path when the
   access is not direct: past mem_size - 4, across a 4 KiB page, or on a
   flagged page (always the last branch). May change V_SCR and V_T1. */
static unsigned v_access_fast(struct VEmit *e, int op, int bytes, int areg, VFix fix[3]);

/* Only the page branch reaches this probe. Return to the inline store
   just after it for unmarked RAM, fall through to the slow call otherwise.
   Like that call, the probe may also change V_F2. */
static void v_store_probe(struct VEmit *e, int bytes, int areg, VFix page);

static void v_ext64(struct VEmit *e, int is_signed, int rd, int rs);
static void v_alu64(struct VEmit *e, int op, int rd, int ra, int rb);
static void v_alui64(struct VEmit *e, int op, int rd, int ra, uint32_t imm);   /* imm < 4096 */
static void v_trunc(struct VEmit *e, int rd, int rs);
static void v_setcc64(struct VEmit *e, int cond, int rd, int ra, int rb);       /* 0 or 1 */

#endif /* M68KJIT_VEMIT_H */
