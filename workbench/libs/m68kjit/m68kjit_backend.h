/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the interface between the translator's core
    (m68kjit_translate.c: decoding, blocks, the run loop) and the code
    generator of the host processor (m68kjit_backend.c). The generic
    m68kjit_backend.c in this directory runs nothing; a processor that can
    run translated code has its own in arch/<cpu>-all/m68kjit, which the
    build takes in its place. Nothing here is part of the interface with
    m68kemu.library.
*/

#ifndef M68KJIT_BACKEND_H
#define M68KJIT_BACKEND_H

#include <stddef.h>
#include <stdint.h>
#include "m68kjit_intern.h"

/* ------------------------------------------------------------------
   State shared with translated code
   ------------------------------------------------------------------ */

/* The condition codes as translated code keeps them: X N Z C V in bits
   4..0. N Z C V are in the order of the AArch64 NZCV bits; swap_cv()
   converts from and to the 68k CCR, where C is bit 0 and V bit 1. */
#define HJF_V 0x01u
#define HJF_C 0x02u
#define HJF_Z 0x04u
#define HJF_N 0x08u
#define HJF_X 0x10u
#define HJF_NZVC 0x0Fu
#define HJF_ALL 0x1Fu

/* Store probes use a signed offset per page. For a positive offset,
   shift the two bitmap bytes at (address >> 4) & 255 right by
   (address >> 1) & 7. A byte tests bit 0. Wider stores test the low
   width / 2 bits and one more bit if the address is odd. */
_Static_assert(M68KJIT_PAGE_SHIFT == 12, "store probe page size");

struct HJState
{
    uint32_t d[8];              /*   0 */
    uint32_t a[8];              /*  32 */
    uint32_t pc;                /*  64 */
    uint32_t flags;             /*  68 */
    uint32_t sr_high;           /*  72: SR bits 15..8 */
    uint32_t abort;             /*  76 */
    uint32_t limit;             /*  80 */
    uint32_t slice_budget;      /*  84 */
    UBYTE *mem;                 /*  88 */
    void *slow;                 /*  96 */
    struct HJCpu *backend;      /* 104 */
    uint32_t work[3];           /* 112: the code generator's own (ST_WORK) */
    uint32_t yield;             /* 124: stop at the next instruction boundary */
    const uint32_t *marks;      /* 128: signed bitmap offsets, see mark_code() */
    const UBYTE *saved;         /* 136: base of those offsets */
    UBYTE pages[];              /* 144: M68KJIT_PAGE_* of each 4 KiB guest page */
};

#define ST_PC     64
#define ST_FLAGS  68
#define ST_SRHI   72
#define ST_ABORT  76
#define ST_LIMIT  80
#define ST_BUDGET 84
#define ST_MEM    88
#define ST_SLOW   96
#define ST_WORK  112
#define ST_YIELD 124
#define ST_MARKS 128
#define ST_SAVED 136
#define ST_PAGES 144

#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
_Static_assert(offsetof(struct HJState, pc) == ST_PC, "state layout");
_Static_assert(offsetof(struct HJState, flags) == ST_FLAGS, "state layout");
_Static_assert(offsetof(struct HJState, sr_high) == ST_SRHI, "state layout");
_Static_assert(offsetof(struct HJState, abort) == ST_ABORT, "state layout");
_Static_assert(offsetof(struct HJState, limit) == ST_LIMIT, "state layout");
_Static_assert(offsetof(struct HJState, slice_budget) == ST_BUDGET, "state layout");
_Static_assert(offsetof(struct HJState, mem) == ST_MEM, "state layout");
_Static_assert(offsetof(struct HJState, slow) == ST_SLOW, "state layout");
_Static_assert(offsetof(struct HJState, work) == ST_WORK, "state layout");
_Static_assert(offsetof(struct HJState, yield) == ST_YIELD, "state layout");
_Static_assert(offsetof(struct HJState, marks) == ST_MARKS, "state layout");
_Static_assert(offsetof(struct HJState, saved) == ST_SAVED, "state layout");
_Static_assert(offsetof(struct HJState, pages) == ST_PAGES, "state layout");
#endif

/* 68k CCR (C bit 0, V bit 1) to and from the flags (V bit 0, C bit 1). */
static inline uint32_t swap_cv(uint32_t f) { return (f & 0x1Cu) | ((f & 1u) << 1) | ((f >> 1) & 1u); }

/* Accesses through the C slow path, and the probes of a division's
   divisor: no access, only whether the read would reach the host. */
enum { SLOW_R8, SLOW_R16, SLOW_R32, SLOW_W8, SLOW_W16, SLOW_W32, SLOW_P16, SLOW_P32, SLOW_KINDS };

#define HJ_MAX_INSNS 64

/* Exit reasons of translated code, as counted in HJStats.exits[]. */
enum
{
    HJ_EXIT_LOOKUP = 1, /* the block ended: the run loop finds the next one */
    HJ_EXIT_BUDGET,     /* back edges and lookups used up for this slice */
    HJ_EXIT_LINEA,      /* A-line opcode: to the bridge dispatcher */
    HJ_EXIT_FAULT,      /* instruction outside the subset, ILLEGAL, Line-F */
    HJ_EXIT_ABORT,      /* a slow access stopped the program */
    HJ_EXIT_YIELD,      /* an MMIO write ended the run at the next boundary */
    HJ_EXIT_COUNT
};

_Static_assert(HJ_MAX_INSNS == M68KJIT_BLOCK_INSNS, "max_block_insns");

/* ------------------------------------------------------------------
   68k instructions as the core decodes them for the code generator
   ------------------------------------------------------------------ */

enum
{
    EA_DN, EA_AN, EA_IND, EA_POST, EA_PRE, EA_DISP, EA_IDX,
    EA_ABS, EA_PCDISP, EA_PCIDX, EA_IMM
};

struct HJEA
{
    uint8_t mode, reg;
    uint8_t xreg, xlong, scale;   /* index register 0-15, .L index, scale shift */
    uint8_t base_suppressed, index_suppressed;
    int32_t disp;
    uint32_t value;               /* address, immediate, or PC-relative address */
};

enum
{
    K_NOP, K_MOVEQ, K_MOVE, K_MOVEA, K_LEA, K_PEA,
    K_LINK, K_UNLK, K_EXG, K_CMPM,
    K_ALU,      /* <ea>,Dn: ADD SUB AND OR CMP */
    K_ALUM,     /* Dn,<ea>: ADD SUB AND OR EOR */
    K_ALUI,     /* #imm,<ea>: ORI ANDI SUBI ADDI EORI CMPI */
    K_ALUA,     /* ADDA SUBA CMPA */
    K_QUICK,    /* ADDQ SUBQ */
    K_ADDX,     /* ADDX SUBX NEGX */
    K_MULW,     /* MULU.W MULS.W */
    K_MULL,     /* MULU.L MULS.L */
    K_DIVW,     /* DIVU.W DIVS.W */
    K_DIVL,     /* DIVU.L DIVS.L DIVUL.L DIVSL.L */
    K_BIT,      /* BTST BCHG BCLR BSET */
    K_BF,       /* BFTST BFEXTU BFCHG BFEXTS BFCLR BFFFO BFSET BFINS */
    K_CAS,      /* CAS.B CAS.W CAS.L */
    K_MOVEP,    /* MOVEP.W MOVEP.L */
    K_TAS,      /* TAS <ea> */
    K_CLR, K_TST, K_NEG, K_NOT, K_SWAP, K_EXTW, K_EXTL, K_EXTBL,
    K_SHIFT,    /* ASL ASR LSL LSR ROL ROR ROXL ROXR */
    K_SCC,
    K_BCC, K_BSR, K_DBCC, K_JSR, K_JMP, K_RTS, K_RTR, K_RTD,
    K_MOVEM,
    K_MOVEFROMSR, K_MOVEFROMCCR, K_MOVETOCCR, K_MOVETOSR, K_LOGICSR,
    K_LINEA, K_FAULT
};
enum { OP_ADD, OP_SUB, OP_AND, OP_OR, OP_EOR, OP_CMP };
enum { SH_LSL, SH_LSR, SH_ASR, SH_ASL, SH_ROL, SH_ROR, SH_ROXL, SH_ROXR };
enum { BIT_TST, BIT_CHG, BIT_CLR, BIT_SET };
enum { BF_TST, BF_EXTU, BF_CHG, BF_EXTS, BF_CLR, BF_FFO, BF_SET, BF_INS };

/* A decoded instruction. src and dst give register numbers as the
   instruction does (0-7 of Dn or An by the mode), but K_EXG gives both as
   0-15: D0-D7, then A0-A7. */
struct HJInsn
{
    uint32_t pc, next, target;
    uint16_t opcode, mask;          /* MOVEM: registers in D0..A7 bit order */
    uint8_t kind, op, size, cond, count;
    uint8_t def, use, need;         /* HJF_* */
    struct HJEA src, dst;
    const char *why;                /* K_FAULT */
    uint32_t bad_at;                /* "fetch outside guest memory": the word */
};

/* The instructions that end a block. */
static inline int is_terminator(int kind)
{
    return kind == K_BCC || kind == K_BSR || kind == K_DBCC || kind == K_JSR ||
           kind == K_JMP || kind == K_RTS || kind == K_RTR || kind == K_RTD ||
           kind == K_LINEA || kind == K_FAULT;
}

/* An address register's step for (An)+ and -(An): A7 keeps word alignment. */
static inline int step_of(int size, int reg) { return size == 1 && reg == 7 ? 2 : size; }

/* Out-of-line slow-stub completion after an MMIO write sets st->yield. */
enum HJYieldMode
{
    HJ_YIELD_NONE = 0,  /* no yield exit on this stub */
    HJ_YIELD_STORE,     /* optional postincrement, then exit */
    HJ_YIELD_LINK,      /* finish LINK An/SP update, then exit */
    HJ_YIELD_BF_W32     /* exit if bit field has no fifth byte */
};

/* Condition codes materialized in the slow stub on MMIO yield when the fast
   path did not need them (or for CLR, where inline flags follow the write so
   an aborted store leaves the currently materialized CCR unchanged). */
enum HJYieldFlags
{
    HJ_YF_NONE = 0,
    HJ_YF_CLR,          /* Z=1, N=V=C=0, X kept */
    HJ_YF_LOGIC,        /* N,Z from stored value in VAL, V=C=0, X kept */
    HJ_YF_ADD,          /* ADD/ADDI/ADDQ: dst = VAL - src, then dst + src */
    HJ_YF_SUB,          /* SUB/SUBI/SUBQ: dst = VAL + src, then dst - src */
    HJ_YF_NEG,          /* NEG: dst = 0 - VAL, then 0 - dst */
    HJ_YF_ADDX,         /* ADDX: dst = VAL - src - X, then dst + src + X */
    HJ_YF_SUBX,         /* SUBX: dst = VAL + src + X, then dst - src - X */
    HJ_YF_NEGX          /* NEGX: dst = 0 - VAL - X, then 0 - dst - X */
};

/* Non-terminator instructions that may store to memory: an MMIO write ends
   the run at their boundary, so all flags are architectural there. */
static inline int insn_writes_mem(const struct HJInsn *in)
{
    switch (in->kind)
    {
    case K_MOVE:
    case K_ALUM:
    case K_ADDX:
    case K_TAS:
    case K_CLR:
    case K_NEG:
    case K_NOT:
    case K_SHIFT:
    case K_SCC:
    case K_MOVEFROMSR:
    case K_MOVEFROMCCR:
        return in->dst.mode != EA_DN;
    case K_ALUI:
        return in->dst.mode != EA_DN && in->op != OP_CMP;
    case K_QUICK:
        return in->dst.mode != EA_DN && in->dst.mode != EA_AN;
    case K_BIT:
        return in->op != BIT_TST && in->dst.mode != EA_DN;
    case K_BF:
        return in->dst.mode != EA_DN &&
               (in->op == BF_CHG || in->op == BF_CLR ||
                in->op == BF_SET || in->op == BF_INS);
    case K_CAS:
    case K_PEA:
    case K_LINK:
        return 1;
    case K_MOVEP:
        return in->op != 0;
    case K_MOVEM:
        return in->count == 0 && in->mask != 0;
    default:
        return 0;
    }
}

/* Stores whose flags can be reconstructed in the slow stub on MMIO yield
   from the stored result in VAL (and the surviving source operand, plus
   untouched X and Z for ADDX/SUBX/NEGX), avoiding dead flag work on direct
   RAM. Only flags this instruction preserves or reads stay live before it. */
static inline int insn_stub_flags(const struct HJInsn *in)
{
    if (in->dst.mode == EA_DN)
        return HJ_YF_NONE;
    switch (in->kind)
    {
    case K_CLR:
        return HJ_YF_CLR;
    case K_MOVE:
    case K_NOT:
        return HJ_YF_LOGIC;
    case K_NEG:
        return HJ_YF_NEG;
    case K_ALUM:
    case K_ALUI:
        if (in->op == OP_AND || in->op == OP_OR || in->op == OP_EOR)
            return HJ_YF_LOGIC;
        if (in->op == OP_ADD)
            return HJ_YF_ADD;
        if (in->op == OP_SUB)
            return HJ_YF_SUB;
        return HJ_YF_NONE;
    case K_QUICK:
        if (in->dst.mode == EA_AN)
            return HJ_YF_NONE;
        return in->op == OP_SUB ? HJ_YF_SUB : HJ_YF_ADD;
    case K_ADDX:
        if (in->count == 1)
            return HJ_YF_NEGX;
        return in->op == OP_SUB ? HJ_YF_SUBX : HJ_YF_ADDX;
    default:
        return HJ_YF_NONE;
    }
}

/* Whether the slow stub must materialize deferred flags on MMIO yield.
   ADD/SUB/NEG can compute only a subset of HJF_ALL on the hot path (such as
   X alone), so the stub materializes all five whenever need != HJF_ALL.
   LOGIC and ADDX/SUBX/NEGX either compute all their flags inline (need != 0)
   or none (need == 0); CLR always defers inline flags past the store. */
static inline int insn_need_stub_flags(int yf, unsigned need)
{
    if (yf == HJ_YF_NONE)
        return 0;
    if (yf == HJ_YF_CLR)
        return 1;
    if (yf == HJ_YF_ADD || yf == HJ_YF_SUB || yf == HJ_YF_NEG)
        return need != HJF_ALL;
    return !need;
}

/* ------------------------------------------------------------------
   The code generator, m68kjit_backend.c of the host processor
   ------------------------------------------------------------------ */

/* The bytes of the buffer a block or the glue is generated into before it
   is copied to code memory, and the room translate() leaves in code memory
   for the next block. */
#define HJ_SCRATCH_BYTES 49152u

/* The glue at the start of the code memory: where translated code enters
   and leaves, and the entries of the C slow path, by SLOW_* kind. enter is
   called from C as uint32_t enter(struct HJState *, const void *block) and
   returns an HJ_EXIT_* reason; the state's pc holds the guest PC then. */
struct HJGlue
{
    uintptr_t enter, exit, lookup, budget, slow[SLOW_KINDS];
};

/* 1 when the code it generates can run here: its processor, and a platform
   that runs code (M68KJIT_PLAT_RUNS). */
int hjb_runs(void);
/* The engine's name and version, as struct M68KEngOps gives it, such as
   "m68kjit 1.0 (AArch64 translator)". */
extern const char hjb_engine_name[];
/* The bytes of its state for translating one block, which the core
   allocates (zeroed) once per domain and hands back to hjb_block(). */
size_t hjb_trans_bytes(void);
/* The glue for code memory at origin, into buf (cap bytes). Fills g and
   returns its size in bytes, 0 when it does not fit. The size does not
   depend on origin. */
size_t hjb_glue(void *trans, uint8_t *buf, size_t cap, uintptr_t origin, struct HJGlue *g);
/* The code of the n decoded instructions in[], a block that starts at the
   guest address start, for code memory at origin, into buf (cap bytes).
   After the last one, a block whose last instruction is no terminator
   continues at its next address. Returns its size in bytes, 0 when it does
   not fit or cannot be encoded: the core then tries fewer instructions. */
size_t hjb_block(void *trans, const struct HJGlue *g, const struct HJInsn *in, unsigned n,
                 uint32_t start, uint8_t *buf, size_t cap, uintptr_t origin);
/* Before translated code runs on this processor after code memory was
   written: what the processor needs beyond m68kjit_plat_code_write_end(),
   such as a context synchronisation. */
void hjb_sync(void);
#ifdef M68KJIT_TEST_SEAMS
/* The encoder's own check against an assembler's words: failures, and a
   line in message. */
int hjb_encoder_self_test(char *message, unsigned long size);
#endif

#endif /* M68KJIT_BACKEND_H */
