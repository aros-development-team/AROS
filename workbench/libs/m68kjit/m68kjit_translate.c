/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the translator's core. It decodes 68k instructions,
    keeps the translated blocks of a domain and their code memory, answers
    the accesses translated code sends to C, and runs blocks. The code of a
    block comes from the code generator of the host processor
    (m68kjit_backend.h): guest memory through the host's map, an exit to the
    host wherever the host has to act, translations shared by the CPUs of a
    domain.
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "m68kjit_intern.h"
#include "m68kjit_platform.h"
#include "m68kjit_backend.h"

#define HJ_BUCKETS 4096u

/* The code memory, the block table and the guest-byte store of a domain
   start at these sizes and double together, HJ_GROW_STEPS times at most,
   whenever one of them is full (grow_code()): from 1 MiB of code, 2048
   blocks and 256 KiB of guest bytes to 16 MiB, 32768 blocks and 4 MiB. */
#define HJ_CODE_BYTES_START  (1u << 20)
#define HJ_MAX_BLOCKS_START  2048u
#define HJ_GUEST_BYTES_START (256u << 10)
#define HJ_GROW_STEPS 4

struct HJBlock
{
    struct HJBlock *next;   /* bucket chain */
    uint32_t pc, end;       /* guest bytes [pc, end) */
    uint32_t epoch;
    uint32_t bytes;
    const uint8_t *code;
    const UBYTE *guest;     /* the guest bytes when translated */
    const uint16_t *starts; /* the offset from pc of each instruction */
    uint16_t ninsns;        /* instructions in the block */
};

struct HJStats
{
    unsigned long blocks;        /* blocks translated */
    unsigned long guest_insns;   /* 68k instructions in them */
    unsigned long host_bytes;    /* host code generated for them */
    unsigned long write_windows; /* code publication windows */
    unsigned long icache_syncs;  /* host instruction cache maintenance */
    unsigned long enters;        /* calls from C into translated code */
    unsigned long exits[HJ_EXIT_COUNT];
    unsigned long slow_accesses; /* guest accesses through the C slow path */
    unsigned long resets;        /* code memory emptied */
    unsigned long max_depth;     /* deepest nesting of execute() */
};

/* The translator state of a domain: code memory, glue, blocks and their
   guest bytes, shared by every CPU of the domain. The host makes one call
   on a domain at a time, so none of it needs a lock. */
struct HJBackend
{
    struct M68KEngDomain *dom;
    uint8_t *code;
    size_t code_bytes;          /* the code memory as it is now */
    size_t code_used, glue_bytes;
    struct HJGlue glue;
    uint32_t (*enter)(struct HJState *, const void *);
    struct HJBlock *buckets[HJ_BUCKETS];
    struct HJBlock *blocks;
    unsigned nblocks, max_blocks;
    UBYTE *guest_bytes;
    size_t guest_used, guest_cap;
    uint8_t *scratch;
    void *trans;                /* the code generator's, hjb_trans_bytes() */
    struct HJStats stats;
    struct HJCpu *cpus;
    uint32_t marks[];           /* see mark_code() */
};

/* The translator state of a CPU: its registers and page flags, which
   translated code reads through its state. */
struct HJCpu
{
    struct HJState *st;
    size_t st_bytes;
    struct M68KEngCPU *owner;
    struct HJBackend *b;
    struct HJCpu *next;
    int declined;               /* a divisor probe found a host read */
};

/* ------------------------------------------------------------------
   68k decoding
   ------------------------------------------------------------------ */

#define M(x) (1u << (x))
#define M_ALL   0x7FFu
#define M_DATA  (M_ALL & ~M(EA_AN))
#define M_ALT   (M(EA_DN) | M(EA_AN) | M(EA_IND) | M(EA_POST) | M(EA_PRE) | M(EA_DISP) | M(EA_IDX) | M(EA_ABS))
#define M_DALT  (M_ALT & ~M(EA_AN))
#define M_MALT  (M_DALT & ~M(EA_DN))
#define M_CTRL  (M(EA_IND) | M(EA_DISP) | M(EA_IDX) | M(EA_ABS) | M(EA_PCDISP) | M(EA_PCIDX))
#define M_CALT  (M(EA_IND) | M(EA_DISP) | M(EA_IDX) | M(EA_ABS))

struct HJDec
{
    const struct M68KEngDomain *dom;
    uint32_t at;
    int bad;
    uint32_t bad_at;
    const UWORD *prefetched;
};

/* Instruction fetch is always direct: from guest memory and never from a
   READ_HOST range (contract, section 4). */
static int mj_fetchable(const struct M68KEngDomain *dom, uint32_t at)
{
    ULONG i;

    if (at > dom->size - 2)
        return 0;
    for (i = 0; i < dom->num_ranges; i++)
        if ((dom->ranges[i].flags & M68KENG_RANGE_READ_HOST) &&
            at + 2 > dom->ranges[i].lo && at < dom->ranges[i].hi)
            return 0;
    return 1;
}

static ULONG mj_opcode(const struct M68KEngDomain *dom, uint32_t pc)
{
    return mj_fetchable(dom, pc) ? (ULONG)(dom->base[pc] << 8 | dom->base[pc + 1]) : 0;
}

static uint16_t fetch16(struct HJDec *d)
{
    uint16_t v = 0;

    if (d->prefetched)
    {
        v = *d->prefetched;
        d->prefetched = NULL;
    }
    else if (!mj_fetchable(d->dom, d->at))
    {
        if (!d->bad)
            d->bad_at = d->at;
        d->bad = 1;
    }
    else
        v = (uint16_t)(d->dom->base[d->at] << 8 | d->dom->base[d->at + 1]);
    d->at += 2;
    return v;
}

static uint32_t fetch32(struct HJDec *d)
{
    uint32_t hi = fetch16(d);

    return hi << 16 | fetch16(d);
}

struct HJIndirect
{
    uint32_t outer;
    unsigned iis;
};

/* One effective address, if its kind is among 'allowed'. The integer
   emitters accept full indexing without a pointer read. */
static int decode_ea_full(struct HJDec *d, int mode, int reg, int size, unsigned allowed,
                          struct HJEA *ea, struct HJIndirect *indirect)
{
    uint32_t base;
    uint16_t ext;

    memset(ea, 0, sizeof(*ea));
    ea->reg = (uint8_t)reg;
    switch (mode)
    {
    case 0: ea->mode = EA_DN; break;
    case 1: ea->mode = EA_AN; break;
    case 2: ea->mode = EA_IND; break;
    case 3: ea->mode = EA_POST; break;
    case 4: ea->mode = EA_PRE; break;
    case 5: ea->mode = EA_DISP; ea->disp = (int16_t)fetch16(d); break;
    case 6:
    case 7:
        if (mode == 7 && reg == 0) { ea->mode = EA_ABS; ea->value = (uint32_t)(int32_t)(int16_t)fetch16(d); break; }
        if (mode == 7 && reg == 1) { ea->mode = EA_ABS; ea->value = fetch32(d); break; }
        if (mode == 7 && reg == 2) { base = d->at; ea->mode = EA_PCDISP; ea->value = base + (uint32_t)(int32_t)(int16_t)fetch16(d); break; }
        if (mode == 7 && reg == 4)
        {
            ea->mode = EA_IMM;
            ea->value = size == 4 ? fetch32(d) : size == 2 ? fetch16(d) : (fetch16(d) & 0xFFu);
            break;
        }
        if (mode == 7 && reg != 3)
            return 0;
        base = d->at;
        ext = fetch16(d);
        ea->mode = mode == 6 ? EA_IDX : EA_PCIDX;
        ea->xreg = (uint8_t)(ext >> 12);
        ea->xlong = (uint8_t)((ext >> 11) & 1);
        ea->scale = (uint8_t)((ext >> 9) & 3);
        if (ext & 0x0100)
        {
            unsigned bd = (ext >> 4) & 3, iis = ext & 7;

            /* BD=00, bit 3 and IIS=100 are reserved. With index
               suppression, only the pre-indexed indirect codes remain. */
            if (!bd || (ext & 8) || iis == 4 || (iis && !indirect) ||
                ((ext & 0x0040) && iis >= 5))
                return 0;
            ea->base_suppressed = (uint8_t)((ext >> 7) & 1);
            ea->index_suppressed = (uint8_t)((ext >> 6) & 1);
            ea->disp = bd == 2 ? (int16_t)fetch16(d) : bd == 3 ? (int32_t)fetch32(d) : 0;
            if (iis)
            {
                indirect->iis = iis;
                if ((iis & 3) == 2)
                    indirect->outer = (uint32_t)(int32_t)(int16_t)fetch16(d);
                if ((iis & 3) == 3)
                    indirect->outer = fetch32(d);
            }
        }
        else
            ea->disp = (int8_t)(ext & 0xFF);
        if (mode == 7)
            ea->value = (ea->base_suppressed ? 0 : base) + (uint32_t)ea->disp;
        break;
    }
    return (allowed & M(ea->mode)) != 0;
}

static int decode_ea(struct HJDec *d, int mode, int reg, int size, unsigned allowed, struct HJEA *ea)
{
    return decode_ea_full(d, mode, reg, size, allowed, ea, NULL);
}

static const uint8_t cond_use[16] =
{
    0, 0, HJF_C | HJF_Z, HJF_C | HJF_Z, HJF_C, HJF_C, HJF_Z, HJF_Z,
    HJF_V, HJF_V, HJF_N, HJF_N, HJF_N | HJF_V, HJF_N | HJF_V,
    HJF_N | HJF_V | HJF_Z, HJF_N | HJF_V | HJF_Z
};

static int fault_insn(struct HJInsn *in, const char *why)
{
    in->kind = K_FAULT;
    in->why = why;
    in->def = 0;
    in->use = HJF_ALL;
    return 0;
}

static int std_size(uint16_t op)
{
    static const int sizes[4] = { 1, 2, 4, 0 };

    return sizes[(op >> 6) & 3];
}

/* Group 4: miscellaneous */
static int decode_misc(struct HJDec *d, uint16_t op, struct HJInsn *in)
{
    int mode = (op >> 3) & 7, reg = op & 7, size = std_size(op);

    if (op == 0x4E71) { in->kind = K_NOP; return 1; }
    if (op == 0x4E74) { in->kind = K_RTD; in->src.disp = (int16_t)fetch16(d); in->use = HJF_ALL; return 1; }
    if (op == 0x4E75) { in->kind = K_RTS; in->use = HJF_ALL; return 1; }
    if (op == 0x4E77) { in->kind = K_RTR; in->def = HJF_ALL; return 1; }
    if ((op & 0xFFF8) == 0x4E50)
    {
        in->kind = K_LINK; in->size = 2; in->dst.reg = (uint8_t)reg;
        in->src.disp = (int16_t)fetch16(d);
        return 1;
    }
    if ((op & 0xFFF8) == 0x4808)
    {
        in->kind = K_LINK; in->size = 4; in->dst.reg = (uint8_t)reg;
        in->src.disp = (int32_t)fetch32(d);
        return 1;
    }
    if ((op & 0xFFF8) == 0x4E58) { in->kind = K_UNLK; in->dst.reg = (uint8_t)reg; return 1; }
    if (op == 0x4AFC) return fault_insn(in, "ILLEGAL");
    if ((op & 0xFFC0) == 0x4E80 || (op & 0xFFC0) == 0x4EC0)
    {
        in->kind = (op & 0x0040) ? K_JMP : K_JSR;
        in->use = HJF_ALL;
        return decode_ea(d, mode, reg, 4, M_CTRL, &in->src) || fault_insn(in, "JSR/JMP mode");
    }
    if ((op & 0xFFF8) == 0x49C0) { in->kind = K_EXTBL; in->dst.reg = (uint8_t)reg; in->def = HJF_NZVC; return 1; }
    if ((op & 0xF1C0) == 0x41C0)
    {
        in->kind = K_LEA;
        in->dst.reg = (uint8_t)((op >> 9) & 7);
        return decode_ea(d, mode, reg, 4, M_CTRL, &in->src) || fault_insn(in, "LEA mode");
    }
    if ((op & 0xFFC0) == 0x40C0)
    {
        in->kind = K_MOVEFROMSR; in->size = 2; in->use = HJF_ALL;
        return decode_ea(d, mode, reg, 2, M_DALT, &in->dst) || fault_insn(in, "MOVE from SR mode");
    }
    if ((op & 0xFFC0) == 0x42C0)
    {
        in->kind = K_MOVEFROMCCR; in->size = 2; in->use = HJF_ALL;
        return decode_ea(d, mode, reg, 2, M_DALT, &in->dst) || fault_insn(in, "MOVE from CCR mode");
    }
    if ((op & 0xFFC0) == 0x44C0 || (op & 0xFFC0) == 0x46C0)
    {
        in->kind = (op & 0x0200) ? K_MOVETOSR : K_MOVETOCCR; in->size = 2; in->def = HJF_ALL;
        return decode_ea(d, mode, reg, 2, M_DATA, &in->src) || fault_insn(in, "MOVE to SR mode");
    }
    if (size && (op & 0xFF00) == 0x4000)
    {
        in->kind = K_ADDX; in->op = OP_SUB; in->count = 1; in->size = (uint8_t)size;
        in->use = HJF_X | HJF_Z; in->def = HJF_ALL;
        return decode_ea(d, mode, reg, size, M_DALT, &in->dst) || fault_insn(in, "NEGX mode");
    }
    if (size && ((op & 0xFF00) == 0x4200 || (op & 0xFF00) == 0x4400 ||
                 (op & 0xFF00) == 0x4600 || (op & 0xFF00) == 0x4A00))
    {
        unsigned allowed = M_DALT;

        switch (op & 0xFF00)
        {
        case 0x4200: in->kind = K_CLR; in->def = HJF_NZVC; break;
        case 0x4400: in->kind = K_NEG; in->def = HJF_ALL; break;
        case 0x4600: in->kind = K_NOT; in->def = HJF_NZVC; break;
        default:
            in->kind = K_TST; in->def = HJF_NZVC;
            allowed = size == 1 ? M_DATA : M_ALL;
            break;
        }
        in->size = (uint8_t)size;
        return decode_ea(d, mode, reg, size, allowed, &in->dst) || fault_insn(in, "unary mode");
    }
    if ((op & 0xFFC0) == 0x4AC0)
    {
        in->kind = K_TAS; in->size = 1; in->def = HJF_NZVC;
        return decode_ea(d, mode, reg, 1, M_DALT, &in->dst) || fault_insn(in, "TAS mode");
    }
    if ((op & 0xFFF8) == 0x4840) { in->kind = K_SWAP; in->dst.reg = (uint8_t)reg; in->def = HJF_NZVC; return 1; }
    if ((op & 0xFFC0) == 0x4840)
    {
        in->kind = K_PEA;
        return decode_ea(d, mode, reg, 4, M_CTRL, &in->src) || fault_insn(in, "PEA mode");
    }
    if ((op & 0xFFF8) == 0x4880) { in->kind = K_EXTW; in->dst.reg = (uint8_t)reg; in->def = HJF_NZVC; return 1; }
    if ((op & 0xFFF8) == 0x48C0) { in->kind = K_EXTL; in->dst.reg = (uint8_t)reg; in->def = HJF_NZVC; return 1; }
    if ((op & 0xFFC0) == 0x4C00)
    {
        uint16_t ext = fetch16(d);

        if (ext & 0x83F8u)
            return fault_insn(in, "MUL.L extension");
        in->kind = K_MULL;
        in->size = 4;
        in->op = (uint8_t)((ext >> 11) & 1);
        in->dst.reg = (uint8_t)((ext >> 12) & 7);
        in->count = (uint8_t)((ext & 7) | (((ext >> 10) & 1) << 3));
        in->def = HJF_NZVC;
        return decode_ea(d, mode, reg, 4, M_DATA, &in->src) || fault_insn(in, "MUL.L mode");
    }
    if ((op & 0xFFC0) == 0x4C40)
    {
        uint16_t ext = fetch16(d);

        if (ext & 0x83F8u)
            return fault_insn(in, "DIV.L extension");
        in->kind = K_DIVL;
        in->size = 4;
        in->op = (uint8_t)((ext >> 11) & 1);
        in->dst.reg = (uint8_t)((ext >> 12) & 7);
        in->count = (uint8_t)((ext & 7) | (((ext >> 10) & 1) << 3));
        in->def = HJF_NZVC;
        in->use = HJF_ALL;
        in->why = "divide by zero";
        return decode_ea(d, mode, reg, 4, M_DATA, &in->src) || fault_insn(in, "DIV.L mode");
    }
    if ((op & 0xFB80) == 0x4880)
    {
        uint16_t mask = fetch16(d);
        int load = (op >> 10) & 1;

        in->kind = K_MOVEM; in->count = (uint8_t)load; in->size = (op & 0x0040) ? 4 : 2;
        if (!decode_ea(d, mode, reg, in->size, load ? (M_CTRL | M(EA_POST)) : (M_CALT | M(EA_PRE)), &in->src))
            return fault_insn(in, "MOVEM mode");
        if (in->src.mode == EA_PRE)
        {
            uint16_t r = 0;
            int i;

            for (i = 0; i < 16; i++)
                if (mask & (1u << i))
                    r |= (uint16_t)(1u << (15 - i));
            mask = r;
        }
        in->mask = mask;
        if ((in->src.mode == EA_PRE || in->src.mode == EA_POST) && (mask & (1u << (8 + in->src.reg))))
            return fault_insn(in, "MOVEM with its address register");
        return 1;
    }
    return fault_insn(in, "opcode outside the subset");
}

static int decode_insn(const struct M68KEngDomain *dom, uint32_t pc, struct HJInsn *in)
{
    struct HJDec d = { .dom = dom, .at = pc };
    uint16_t op;
    int mode, reg, size, ok = 1;

    memset(in, 0, sizeof(*in));
    in->pc = pc;
    op = fetch16(&d);
    in->opcode = op;
    mode = (op >> 3) & 7;
    reg = op & 7;
    size = std_size(op);

    switch (op >> 12)
    {
    case 0x0:
    {
        static const int8_t ops[8] = { OP_OR, OP_AND, OP_SUB, OP_ADD, -1, OP_EOR, OP_CMP, -1 };
        int which = ops[(op >> 9) & 7];

        if (op & 0x0100)
        {
            int bop = (op >> 6) & 3;
            unsigned allowed = bop == BIT_TST ? M_DATA : M_DALT;

            if (mode == 1)
            {
                in->kind = K_MOVEP;
                in->op = (uint8_t)((op >> 7) & 1);
                in->size = (op & 0x0040) ? 4 : 2;
                in->dst.reg = (uint8_t)((op >> 9) & 7);
                in->src.reg = (uint8_t)reg;
                in->src.disp = (int16_t)fetch16(&d);
                break;
            }
            in->kind = K_BIT; in->op = (uint8_t)bop;
            in->size = mode == 0 ? 4 : 1;
            in->src.mode = EA_DN; in->src.reg = (uint8_t)((op >> 9) & 7);
            in->def = HJF_Z;
            ok = decode_ea(&d, mode, reg, 1, allowed, &in->dst) || fault_insn(in, "bit mode");
            break;
        }
        if ((op & 0xFF00) == 0x0800)
        {
            int bop = (op >> 6) & 3;
            unsigned allowed = bop == BIT_TST ? (M_DATA & ~M(EA_IMM)) : M_DALT;

            in->kind = K_BIT; in->op = (uint8_t)bop;
            in->size = mode == 0 ? 4 : 1;
            in->src.mode = EA_IMM; in->src.value = fetch16(&d) & 0xFFu;
            in->def = HJF_Z;
            ok = decode_ea(&d, mode, reg, 1, allowed, &in->dst) || fault_insn(in, "bit mode");
            break;
        }
        if ((op & 0x3F) == 0x3C && (which == OP_OR || which == OP_AND || which == OP_EOR) &&
            (size == 1 || size == 2))
        {
            in->kind = K_LOGICSR; in->op = (uint8_t)which; in->size = (uint8_t)size;
            in->src.value = fetch16(&d);
            in->use = HJF_ALL; in->def = HJF_ALL;
            break;
        }
        if (!size && (op & 0x3F) != 0x3C &&
            ((op & 0xFF00) == 0x0A00 || (op & 0xFF00) == 0x0C00 || (op & 0xFF00) == 0x0E00))
        {
            uint16_t ext = fetch16(&d);

            if (ext & 0xFE38u)
            {
                ok = fault_insn(in, "CAS extension");
                break;
            }
            in->kind = K_CAS;
            in->size = (op >> 9) == 5 ? 1 : (op >> 9) == 6 ? 2 : 4;
            in->src.reg = (uint8_t)(ext & 7);
            in->count = (uint8_t)((ext >> 6) & 7);
            in->def = HJF_NZVC;
            ok = decode_ea(&d, mode, reg, in->size, M_MALT, &in->dst) || fault_insn(in, "CAS mode");
            break;
        }
        if (which < 0 || !size || (op & 0x3F) == 0x3C)
        {
            ok = fault_insn(in, "opcode outside the subset");
            break;
        }
        in->kind = K_ALUI; in->op = (uint8_t)which; in->size = (uint8_t)size;
        in->src.mode = EA_IMM;
        in->src.value = size == 4 ? fetch32(&d) : size == 2 ? fetch16(&d) : (fetch16(&d) & 0xFFu);
        in->def = (which == OP_ADD || which == OP_SUB) ? HJF_ALL : HJF_NZVC;
        ok = decode_ea(&d, mode, reg, size,
                       M_DALT | (which == OP_CMP ? (M(EA_PCDISP) | M(EA_PCIDX)) : 0),
                       &in->dst) || fault_insn(in, "immediate mode");
        break;
    }
    case 0x1: case 0x2: case 0x3:
    {
        int msize = (op >> 12) == 1 ? 1 : (op >> 12) == 3 ? 2 : 4;
        int dmode = (op >> 6) & 7, dreg = (op >> 9) & 7;

        in->size = (uint8_t)msize;
        if (!decode_ea(&d, mode, reg, msize, msize == 1 ? M_DATA : M_ALL, &in->src))
        {
            ok = fault_insn(in, "MOVE source");
            break;
        }
        if (dmode == 1)
        {
            in->kind = K_MOVEA;
            in->dst.mode = EA_AN; in->dst.reg = (uint8_t)dreg;
            if (msize == 1)
                ok = fault_insn(in, "MOVEA.B");
            break;
        }
        in->kind = K_MOVE; in->def = HJF_NZVC;
        ok = decode_ea(&d, dmode, dreg, msize, M_DALT, &in->dst) || fault_insn(in, "MOVE destination");
        break;
    }
    case 0x4:
        ok = decode_misc(&d, op, in);
        break;
    case 0x5:
        if (size == 0)
        {
            in->cond = (uint8_t)((op >> 8) & 15);
            in->use = cond_use[in->cond];
            if (mode == 1)
            {
                uint32_t base = d.at;

                in->kind = K_DBCC; in->dst.reg = (uint8_t)reg;
                in->next = base + 2;
                in->target = base + (uint32_t)(int32_t)(int16_t)fetch16(&d);
                in->use = HJF_ALL;
                break;
            }
            in->kind = K_SCC; in->size = 1;
            ok = decode_ea(&d, mode, reg, 1, M_DALT, &in->dst) || fault_insn(in, "Scc mode");
            break;
        }
        in->kind = K_QUICK; in->op = (op & 0x0100) ? OP_SUB : OP_ADD;
        in->size = (uint8_t)size; in->count = (uint8_t)(((op >> 9) & 7) ? ((op >> 9) & 7) : 8);
        ok = decode_ea(&d, mode, reg, size, size == 1 ? M_DALT : M_ALT, &in->dst) || fault_insn(in, "quick mode");
        if (ok)
            in->def = in->dst.mode == EA_AN ? 0 : HJF_ALL;
        break;
    case 0x6:
    {
        uint32_t base = d.at;
        int32_t disp = (int8_t)(op & 0xFF);

        if ((op & 0xFF) == 0x00)
            disp = (int16_t)fetch16(&d);
        else if ((op & 0xFF) == 0xFF)
            disp = (int32_t)fetch32(&d);
        in->target = base + (uint32_t)disp;
        in->cond = (uint8_t)((op >> 8) & 15);
        if (in->cond == 1)
        {
            in->kind = K_BSR; in->use = HJF_ALL;
        }
        else
        {
            in->kind = K_BCC; in->use = HJF_ALL;
        }
        break;
    }
    case 0x7:
        if (op & 0x0100)
        {
            ok = fault_insn(in, "opcode outside the subset");
            break;
        }
        in->kind = K_MOVEQ; in->dst.reg = (uint8_t)((op >> 9) & 7);
        in->src.value = (uint32_t)(int32_t)(int8_t)(op & 0xFF);
        in->def = HJF_NZVC;
        break;
    case 0x8: case 0x9: case 0xB: case 0xC: case 0xD:
    {
        int group = op >> 12, opmode = (op >> 6) & 7, dn = (op >> 9) & 7;
        int alu = group == 0x8 ? OP_OR : group == 0x9 ? OP_SUB : group == 0xC ? OP_AND :
                  group == 0xD ? OP_ADD : OP_CMP;

        if (opmode == 3 || opmode == 7)
        {
            if (group == 0xC)
            {
                in->kind = K_MULW; in->op = (uint8_t)(opmode == 7); in->size = 2;
                in->dst.mode = EA_DN; in->dst.reg = (uint8_t)dn;
                in->def = HJF_NZVC;
                ok = decode_ea(&d, mode, reg, 2, M_DATA, &in->src) || fault_insn(in, "MUL.W mode");
                break;
            }
            if (group == 0x8)
            {
                in->kind = K_DIVW; in->op = (uint8_t)(opmode == 7); in->size = 2;
                in->dst.mode = EA_DN; in->dst.reg = (uint8_t)dn;
                in->def = HJF_NZVC;
                in->use = HJF_ALL;
                in->why = "divide by zero";
                ok = decode_ea(&d, mode, reg, 2, M_DATA, &in->src) || fault_insn(in, "DIV.W mode");
                break;
            }
            in->kind = K_ALUA; in->op = (uint8_t)alu; in->size = opmode == 3 ? 2 : 4;
            in->dst.mode = EA_AN; in->dst.reg = (uint8_t)dn;
            in->def = alu == OP_CMP ? HJF_NZVC : 0;
            ok = decode_ea(&d, mode, reg, in->size, M_ALL, &in->src) || fault_insn(in, "address mode");
            break;
        }
        in->size = (uint8_t)(1 << (opmode & 3));
        if (opmode < 3)
        {
            unsigned allowed = (alu == OP_OR || alu == OP_AND) ? M_DATA : (in->size == 1 ? M_DATA : M_ALL);

            in->kind = K_ALU; in->op = (uint8_t)alu;
            in->dst.mode = EA_DN; in->dst.reg = (uint8_t)dn;
            in->def = (alu == OP_ADD || alu == OP_SUB) ? HJF_ALL : HJF_NZVC;
            ok = decode_ea(&d, mode, reg, in->size, allowed, &in->src) || fault_insn(in, "source mode");
            break;
        }
        if (group == 0xB)
        {
            if (mode == 1)
            {
                in->kind = K_CMPM;
                in->src.reg = (uint8_t)reg;
                in->dst.reg = (uint8_t)dn;
                in->def = HJF_NZVC;
                break;
            }
            alu = OP_EOR;
        }
        if ((group == 0x9 || group == 0xD) && (mode == 0 || mode == 1))
        {
            in->kind = K_ADDX; in->op = (uint8_t)alu; in->count = 0;
            in->src.mode = mode ? EA_PRE : EA_DN; in->src.reg = (uint8_t)reg;
            in->dst.mode = mode ? EA_PRE : EA_DN; in->dst.reg = (uint8_t)dn;
            in->use = HJF_X | HJF_Z; in->def = HJF_ALL;
            break;
        }
        if (group == 0xC && ((opmode == 5 && (mode == 0 || mode == 1)) || (opmode == 6 && mode == 1)))
        {
            in->kind = K_EXG;
            in->src.reg = (uint8_t)(opmode == 5 && mode == 1 ? 8 + dn : dn);
            in->dst.reg = (uint8_t)(mode == 1 ? 8 + reg : reg);
            break;
        }
        in->kind = K_ALUM; in->op = (uint8_t)alu;
        in->src.mode = EA_DN; in->src.reg = (uint8_t)dn;
        in->def = (alu == OP_ADD || alu == OP_SUB) ? HJF_ALL : HJF_NZVC;
        ok = decode_ea(&d, mode, reg, in->size, alu == OP_EOR ? M_DALT : M_MALT, &in->dst) ||
             fault_insn(in, "ADDX/SUBX/ABCD/SBCD/EXG");
        break;
    }
    case 0xA:
        in->kind = K_LINEA; in->use = HJF_ALL;
        break;
    case 0xE:
    {
        static const uint8_t sops[4][2] = {
            { SH_ASR, SH_ASL }, { SH_LSR, SH_LSL },
            { SH_ROXR, SH_ROXL }, { SH_ROR, SH_ROL }
        };
        int left = (op >> 8) & 1, type;

        if (size == 0)
        {
            if (op & 0x0800)
            {
                uint16_t ext = fetch16(&d);
                int bf_op = (op >> 8) & 7;
                int do_reg = (ext >> 11) & 1, of = (ext >> 6) & 31;
                int dw_reg = (ext >> 5) & 1, wi = ext & 31;
                unsigned allowed = (bf_op == BF_TST || bf_op == BF_EXTU ||
                                    bf_op == BF_EXTS || bf_op == BF_FFO)
                                   ? (M(EA_DN) | M_CTRL) : (M(EA_DN) | M_CALT);

                if ((ext & 0x8000u) || ((bf_op & 1) == 0 && (ext & 0x7000u)) ||
                    (do_reg && (of & 0x18)) || (dw_reg && (wi & 0x18)))
                {
                    ok = fault_insn(in, "bitfield extension");
                    break;
                }
                in->kind = K_BF;
                in->op = (uint8_t)bf_op;
                in->mask = ext;
                in->def = HJF_NZVC;
                ok = decode_ea(&d, mode, reg, 4, allowed, &in->dst) || fault_insn(in, "bitfield mode");
                break;
            }
            type = (op >> 9) & 3;
            in->kind = K_SHIFT; in->size = 2; in->count = 1;
            in->src.mode = EA_IMM;
            in->op = sops[type][left];
            in->use = type == 2 ? HJF_X : 0;
            in->def = type == 3 ? HJF_NZVC : HJF_ALL;
            ok = decode_ea(&d, mode, reg, 2, M_MALT, &in->dst) || fault_insn(in, "shift mode");
            break;
        }
        type = (op >> 3) & 3;
        in->kind = K_SHIFT; in->size = (uint8_t)size;
        in->dst.mode = EA_DN; in->dst.reg = (uint8_t)reg;
        in->op = sops[type][left];
        if (op & 0x0020)
        {
            in->src.mode = EA_DN;
            in->src.reg = (uint8_t)((op >> 9) & 7);
            in->use = type == 3 ? 0 : HJF_X;
        }
        else
        {
            in->src.mode = EA_IMM;
            in->count = (uint8_t)(((op >> 9) & 7) ? ((op >> 9) & 7) : 8);
            in->use = type == 2 ? HJF_X : 0;
        }
        in->def = type == 3 ? HJF_NZVC : HJF_ALL;
        break;
    }
    default:
        ok = fault_insn(in, (op >> 12) == 0xF ? "Line-F" : "opcode outside the subset");
        break;
    }
    if (d.bad)
    {
        ok = fault_insn(in, "fetch outside guest memory");
        in->bad_at = d.bad_at;
    }
    if (!in->next)
        in->next = d.at;
    if (in->kind == K_BSR || in->kind == K_BCC)
        in->next = d.at;
    return ok;
}

/* Library execution cannot silently discard a stack-bank switch, trace
   or privilege exception. Keep full SR writes outside this first model;
   CCR-only instructions and native flag updates remain supported. */
static void decode_backend(const struct M68KEngDomain *dom, uint32_t pc,
                           struct HJInsn *in, int library_mode)
{
    decode_insn(dom, pc, in);
    if (library_mode && (in->kind == K_MOVETOSR ||
        (in->kind == K_LOGICSR && in->size == 2)))
        fault_insn(in, "full SR write is outside the library JIT model");
}


/* Which flags each instruction must compute: those a later instruction of
   the block reads before another sets them. Architectural CCR must be
   complete at every exit, including a store to code or MMIO. For stores
   covered by insn_stub_flags(), the stub supplies deferred flags on
   yield, so need only carries flags read later in the block and only flags
   the store preserves or reads stay live before it. */
static void flag_liveness(struct HJInsn *in, unsigned n)
{
    uint8_t live = HJF_ALL;

    while (n--)
    {
        if (insn_writes_mem(&in[n]))
        {
            if (insn_stub_flags(&in[n]) != HJ_YF_NONE)
            {
                in[n].need = in[n].def & live;
                live = (uint8_t)(((live | HJF_ALL) & ~in[n].def) | in[n].use);
                continue;
            }
            live = HJF_ALL;
        }
        in[n].need = in[n].def & live;
        live = (uint8_t)((live & ~in[n].def) | in[n].use);
    }
}

/* ------------------------------------------------------------------
   Translation of a block
   ------------------------------------------------------------------ */

/* Decode a block of at most 'max' instructions at pc and generate its code
   into the scratch buffer for code memory at origin. Returns the number of
   68k instructions and the bytes of code (0 when the code generator could
   not make it), sets *end, and gives in starts the offset from pc of each
   instruction. */
static unsigned translate_into(struct HJBackend *b, uint32_t pc, unsigned max, uintptr_t origin,
                               uint32_t *end, uint16_t *starts, size_t *bytes)
{
    struct HJInsn insns[HJ_MAX_INSNS];
    unsigned n = 0, i;
    uint32_t at = pc;

    while (n < max)
    {
        if (n && b->dom->fpu_enabled && mj_fpu_candidate((UWORD)mj_opcode(b->dom, at)))
            break;
        decode_backend(b->dom, at, &insns[n], 1);
        at = insns[n].next;
        if (is_terminator(insns[n++].kind))
            break;
    }
    flag_liveness(insns, n);
    for (i = 0; i < n; i++)
        starts[i] = (uint16_t)(insns[i].pc - pc);
    *bytes = hjb_block(b->trans, &b->glue, insns, n, pc, b->scratch, HJ_SCRATCH_BYTES, origin);
    /* After every word decoded, the extension words of a faulting
       instruction too: a new one can make it valid. translate() keeps the
       end inside guest memory. */
    *end = insns[n - 1].next;
    return n;
}

/* ------------------------------------------------------------------
   Code memory
   ------------------------------------------------------------------ */

static void code_write_begin(struct HJBackend *b)
{
    b->stats.write_windows++;
    m68kjit_plat_code_write_begin(b->code, b->code_bytes);
}

static void code_write_end(struct HJBackend *b, const uint8_t *start, size_t bytes)
{
    b->stats.icache_syncs++;
    m68kjit_plat_code_write_end(b->code, b->code_bytes, (void *)(uintptr_t)start, bytes);
    /* this processor runs the code next, perhaps in the same run */
    hjb_sync();
}

static void *code_alloc(size_t bytes)
{
    void *code;

#ifdef M68KJIT_TEST_SEAMS
    if (mj_test_fail_next())
        return NULL;
#endif
    code = m68kjit_plat_code_alloc(bytes);
#ifdef M68KJIT_TEST_SEAMS
    if (code)
        m68kjit_test_exec_live += (long)bytes;
#endif
    return code;
}

static void code_free(void *code, size_t bytes)
{
    if (!code)
        return;
#ifdef M68KJIT_TEST_SEAMS
    m68kjit_test_exec_live -= (long)bytes;
#endif
    m68kjit_plat_code_free(code, bytes);
}

/* Zero is reserved for stale stamps. Even on wrap a store may be in
   the middle of a block, so do not recycle any code here. */
void mj_tr_invalidate(struct M68KEngDomain *dom)
{
    if (++dom->epoch == 0)
    {
        struct HJBackend *b = dom->code;
        unsigned i;

        for (i = 0; i < b->nblocks; i++)
            b->blocks[i].epoch = 0;
        dom->epoch = 1;
    }
}

/* One bit per aligned program word. Reserve space in the same store as
   the saved bytes, after the first block so offset zero is never used.
   Only positive signed offsets allow a store in the stub. A page with
   any host writes needs exact routing in C, which still uses its bitmap.
   Pad for a two-byte probe at the last byte and keep the next block aligned.
   Marks of unlinked blocks can only cause extra checks until reset. */
#define HJ_MARK_HOST 0x80000000u
#define HJ_MARK_BYTES (1u << (M68KJIT_PAGE_SHIFT - 4))
#define HJ_MARK_SPACE (HJ_MARK_BYTES + 4u)
_Static_assert((HJ_GUEST_BYTES_START << HJ_GROW_STEPS) < HJ_MARK_HOST, "bitmap offset");

static void mark_code(struct HJBackend *b, uint32_t pc, uint32_t end)
{
    uint32_t word;

    for (word = pc >> 1; word <= ((end - 1) >> 1); word++)
    {
        uint32_t page = word >> (M68KJIT_PAGE_SHIFT - 1);
        uint32_t offset = b->marks[page] & ~HJ_MARK_HOST;

        if (!offset)
        {
            struct HJCpu *c;

            b->marks[page] = offset = (uint32_t)b->guest_used;
            if (b->dom->pages[page] & M68KJIT_PAGE_WRITE_HOST)
                b->marks[page] |= HJ_MARK_HOST;
            memset(b->guest_bytes + offset, 0, HJ_MARK_SPACE);
            b->guest_used += HJ_MARK_SPACE;
            for (c = b->cpus; c; c = c->next)
                c->st->pages[page] |= M68KJIT_PAGE_WRITE_HOST;
        }
        b->guest_bytes[offset + ((word >> 3) & (HJ_MARK_BYTES - 1))] |= 1u << (word & 7);
    }
}

static int code_at(const struct HJBackend *b, uint32_t addr)
{
    uint32_t offset = b->marks[addr >> M68KJIT_PAGE_SHIFT] & ~HJ_MARK_HOST;

    return offset && (b->guest_bytes[offset + ((addr >> 4) & (HJ_MARK_BYTES - 1))] &
                      (1u << ((addr >> 1) & 7)));
}

/* Empties the code memory of the domain. */
static void reset_code(struct HJBackend *b)
{
    struct HJCpu *c;

    memset(b->marks, 0, b->dom->npages * sizeof(*b->marks));
    for (c = b->cpus; c; c = c->next)
    {
        c->st->saved = b->guest_bytes;  /* grow_code() may have replaced it */
        memcpy(c->st->pages, b->dom->pages, b->dom->npages);
    }
    b->code_used = b->glue_bytes;
    memset(b->buckets, 0, sizeof(b->buckets));
    b->nblocks = 0;
    b->guest_used = 0;
    b->stats.resets++;
    mj_count(&b->dom->counters.code_resets, 1);
}

/* The glue for code memory at origin, into the scratch buffer: its size,
   0 when it does not fit there; its size does not depend on origin. */
static size_t glue_emit(struct HJBackend *b, const uint8_t *origin)
{
    return hjb_glue(b->trans, b->scratch, HJ_SCRATCH_BYTES, (uintptr_t)origin, &b->glue);
}

/* The glue that glue_emit() left in the scratch buffer goes to the start
   of the code memory, which holds nothing else after this. */
static void glue_publish(struct HJBackend *b, size_t bytes)
{
    uintptr_t entry = b->glue.enter;

    code_write_begin(b);
    memcpy(b->code, b->scratch, bytes);
    code_write_end(b, b->code, bytes);
    /* blocks start aligned for every code generator */
    b->glue_bytes = b->code_used = (bytes + 15u) & ~(size_t)15u;
    memcpy(&b->enter, &entry, sizeof(entry));
}

/* The blocks of the table that a lookup still finds. A block whose guest
   bytes changed leaves its chain when it is looked up again (get_block()),
   and its place in the table stays used until the next reset. */
static unsigned linked_blocks(const struct HJBackend *b)
{
    const struct HJBlock *blk;
    unsigned i, n = 0;

    for (i = 0; i < HJ_BUCKETS; i++)
        for (blk = b->buckets[i]; blk; blk = blk->next)
            n++;
    return n;
}

/* The next size of the code memory, the block table and the guest-byte
   store, when there is one, at least half of the blocks are still in use,
   and there is memory for all three; otherwise they stay as they are. A
   program that changes a little code again and again fills them with
   blocks nothing finds any more: emptying them is enough for it. The
   caller empties them next (reset_code()), so nothing they held is
   carried over, and no translated code is running (translate()). */
static void grow_code(struct HJBackend *b)
{
    size_t code_bytes = b->code_bytes * 2, guest_cap = b->guest_cap * 2;
    unsigned max_blocks = b->max_blocks * 2;
    uint8_t *code;
    struct HJBlock *blocks;
    UBYTE *guest_bytes;

    if (b->code_bytes >= ((size_t)HJ_CODE_BYTES_START << HJ_GROW_STEPS) || linked_blocks(b) * 2 < b->nblocks)
        return;
    code = code_alloc(code_bytes);
    blocks = mj_alloc(max_blocks * sizeof(*blocks));
    guest_bytes = mj_alloc(guest_cap);
    if (!code || !blocks || !guest_bytes)
    {
        code_free(code, code_bytes);
        mj_free(blocks, max_blocks * sizeof(*blocks));
        mj_free(guest_bytes, guest_cap);
        return;
    }
    code_free(b->code, b->code_bytes);
    mj_free(b->blocks, b->max_blocks * sizeof(*b->blocks));
    mj_free(b->guest_bytes, b->guest_cap);
    b->code = code;
    b->code_bytes = code_bytes;
    b->blocks = blocks;
    b->max_blocks = max_blocks;
    b->guest_bytes = guest_bytes;
    b->guest_cap = guest_cap;
    /* the glue has the size it had in mj_tr_domain_create(), where it fit */
    glue_publish(b, glue_emit(b, b->code));
}

/* ------------------------------------------------------------------
   The C side: slow accesses, blocks
   ------------------------------------------------------------------ */

/* An access is direct when it lies inside guest memory and touches no
   range that sends this kind of access to the host (contract, section 4). */
static int mj_direct(const struct M68KEngDomain *dom, uint32_t addr, uint32_t width, ULONG flag)
{
    ULONG i;

    if ((uint64_t)addr + width > dom->size)
        return 0;
    for (i = 0; i < dom->num_ranges; i++)
        if ((dom->ranges[i].flags & flag) &&
            addr < dom->ranges[i].hi && dom->ranges[i].lo < (uint64_t)addr + width)
            return 0;
    return 1;
}

/* A byte or word read from guest memory or from the host. A host answer
   of 1 stops the run at once: no other host access is made in it. */
static uint32_t mj_read(struct HJCpu *c, uint32_t addr, uint32_t width, uint32_t pc)
{
    const struct M68KEngDomain *dom = c->owner->domain;
    ULONG value = 0;

    if (c->st->abort)
        return 0;
    if (mj_direct(dom, addr, width, M68KENG_RANGE_READ_HOST))
        return width == 1 ? dom->base[addr] : (uint32_t)(dom->base[addr] << 8 | dom->base[addr + 1]);
    /* Either host callback can also change unrelated program memory. */
    mj_tr_invalidate(c->owner->domain);
    if (dom->host->read(dom->host_domain, c->owner->host_cpu, addr, width, pc, &value))
    {
        c->st->abort = 1;
        return 0;
    }
    return width == 1 ? (value & 0xFFu) : (value & 0xFFFFu);
}

/* A range that sends both reads and writes to the host is device MMIO
   (custom chips, CIA). A write there can raise or unmask an interrupt, so
   the run ends at the instruction's boundary for the host to poll it. */
static int mj_mmio_write(const struct M68KEngDomain *dom, uint32_t addr, uint32_t width)
{
    const ULONG mmio = M68KENG_RANGE_READ_HOST | M68KENG_RANGE_WRITE_HOST;
    ULONG i;

    for (i = 0; i < dom->num_ranges; i++)
        if ((dom->ranges[i].flags & mmio) == mmio &&
            addr < dom->ranges[i].hi && dom->ranges[i].lo < (uint64_t)addr + width)
            return 1;
    return 0;
}

/* Upper exclusive bound for the inline fast path (dom->size >= 0x1000):
   addr >= limit routes to the slow path, matching addr > dom->size - 4.
   With limit 0 even an access at address 0 goes through its slow stub.
   Thus after a hit the final store always sees the pending yield. */
static uint32_t mj_fast_limit(const struct M68KEngDomain *dom)
{
    return dom->size - 3u;
}

/* The stubs test for any yield. Only MMIO ends the run. One instruction
   can write both code and MMIO, in either order. */
#define MJ_YIELD_MMIO 1u
#define MJ_YIELD_CODE 2u

static void mj_write(struct HJCpu *c, uint32_t addr, uint32_t width, uint32_t value, uint32_t pc)
{
    struct M68KEngDomain *dom = c->owner->domain;
    int direct;

    if (c->st->abort)
        return;
    direct = mj_direct(dom, addr, width, M68KENG_RANGE_WRITE_HOST);
    if (direct)
    {
        if (width == 1)
            dom->base[addr] = (UBYTE)value;
        else
        {
            dom->base[addr] = (UBYTE)(value >> 8);
            dom->base[addr + 1] = (UBYTE)value;
        }
    }
    else
    {
        mj_tr_invalidate(dom);
        if (dom->host->write(dom->host_domain, c->owner->host_cpu, addr, width, value, pc))
        {
            c->st->abort = 1;
            return;
        }
        if (mj_mmio_write(dom, addr, width))
        {
            c->st->yield |= MJ_YIELD_MMIO;
            c->st->limit = 0;
        }
    }
    /* A write-only host range can hold code too. An odd word can touch
       two aligned words, even on different pages. */
    if ((addr < dom->size && code_at(c->b, addr)) ||
        (width == 2 && (addr & 1) && addr + 1 < dom->size && code_at(c->b, addr + 1)))
    {
        if (direct)
            mj_tr_invalidate(dom);
        c->st->yield |= MJ_YIELD_CODE;
        c->st->limit = 0;
    }
}

/* Called from translated code. A longword is two word accesses, the word
   at addr first, each routed by itself. Stores return the written value so
   the out-of-line stub can compute deferred flags (NZVC, and X for
   arithmetic stores) on yield. */
static uint32_t slow_access(struct HJState *st, uint32_t addr, uint32_t value, uint32_t kind, uint32_t pc)
{
    struct HJCpu *c = st->backend;
    uint32_t hi;

    if (kind == SLOW_P16 || kind == SLOW_P32)
    {
        /* a divisor probe: no access and no host call */
        const struct M68KEngDomain *dom = c->owner->domain;

        c->declined = !mj_direct(dom, addr, 2, M68KENG_RANGE_READ_HOST) ||
                      (kind == SLOW_P32 && !mj_direct(dom, addr + 2, 2, M68KENG_RANGE_READ_HOST));
        return (uint32_t)c->declined;
    }
    c->b->stats.slow_accesses++;
    switch (kind)
    {
    case SLOW_R8: return mj_read(c, addr, 1, pc);
    case SLOW_R16: return mj_read(c, addr, 2, pc);
    case SLOW_R32:
        hi = mj_read(c, addr, 2, pc);
        return hi << 16 | mj_read(c, addr + 2, 2, pc);
    case SLOW_W8: mj_write(c, addr, 1, value & 0xFFu, pc); return value;
    case SLOW_W16: mj_write(c, addr, 2, value & 0xFFFFu, pc); return value;
    default:
        mj_write(c, addr, 2, value >> 16, pc);
        mj_write(c, addr + 2, 2, value & 0xFFFFu, pc);
        return value;
    }
}


static unsigned bucket_of(uint32_t pc) { return (pc >> 1) & (HJ_BUCKETS - 1); }

/* Called only from mj_tr_run(), between blocks: no translated code is
   running, so the code memory can be emptied here. Not reentrant. */
static struct HJBlock *translate(struct HJBackend *b, uint32_t pc)
{
    unsigned max = HJ_MAX_INSNS, n = 0, attempt;
    uint32_t end = pc;
    uint16_t starts[HJ_MAX_INSNS];
    struct HJBlock *blk;
    size_t bytes = 0;

    for (attempt = 0; attempt < 2; attempt++)
    {
        /* Even at 40 bytes per instruction a block spans at most two pages. */
        if (b->code_bytes - b->code_used < HJ_SCRATCH_BYTES || b->nblocks >= b->max_blocks ||
            b->guest_cap - b->guest_used < 4u * HJ_MAX_INSNS * 10u + 2u * HJ_MARK_SPACE)
        {
            grow_code(b);
            reset_code(b);
        }
        for (;;)
        {
            n = translate_into(b, pc, max, (uintptr_t)(b->code + b->code_used), &end, starts, &bytes);
            if (bytes || max == 1)
                break;
            max = n > 1 ? n / 2 : 1;
        }
        if (bytes)
            break;
    }
    if (end > b->dom->size)
        end = b->dom->size;
    if (!bytes || end <= pc)
        return NULL;

    code_write_begin(b);
    memcpy(b->code + b->code_used, b->scratch, bytes);
    code_write_end(b, b->code + b->code_used, bytes);

    blk = &b->blocks[b->nblocks++];
    blk->pc = pc;
    blk->end = end;
    blk->epoch = b->dom->epoch;
    blk->bytes = (uint32_t)bytes;
    blk->code = b->code + b->code_used;
    /* the next block starts aligned for every code generator */
    b->code_used += (bytes + 15u) & ~(size_t)15u;
    memcpy(b->guest_bytes + b->guest_used, b->dom->base + pc, end - pc);
    blk->guest = b->guest_bytes + b->guest_used;
    b->guest_used += (end - pc + 3u) & ~3u;
    /* the instruction offsets beside the guest bytes; the room check above
       leaves space for both */
    memcpy(b->guest_bytes + b->guest_used, starts, n * sizeof(starts[0]));
    blk->starts = (const uint16_t *)(const void *)(b->guest_bytes + b->guest_used);
    blk->ninsns = (uint16_t)n;
    b->guest_used += (n * sizeof(starts[0]) + 3u) & ~3u;
    mark_code(b, pc, end);
    blk->next = b->buckets[bucket_of(pc)];
    b->buckets[bucket_of(pc)] = blk;

    b->stats.blocks++;
    b->stats.guest_insns += n;
    b->stats.host_bytes += bytes;
    mj_count(&b->dom->counters.blocks, 1);
    mj_count(&b->dom->counters.insns, n);
    return blk;
}

/* Compare the whole saved interval once after a possible change. */
static struct HJBlock *get_block(struct HJCpu *c, uint32_t pc)
{
    struct HJBackend *b = c->b;
    struct HJBlock **link = &b->buckets[bucket_of(pc)], *blk;

    for (blk = *link; blk; link = &blk->next, blk = blk->next)
    {
        if (blk->pc != pc)
            continue;
        if (blk->epoch == b->dom->epoch)
            return blk;
#ifdef M68KJIT_TEST_SEAMS
        b->dom->comparisons++;
#endif
        if (memcmp(b->dom->base + pc, blk->guest, blk->end - pc) == 0)
        {
            blk->epoch = b->dom->epoch;
            return blk;
        }
        *link = blk->next;
        break;
    }
    return translate(b, pc);
}

int mj_tr_runs(void)
{
    return hjb_runs();
}

#ifdef M68KJIT_TEST_SEAMS
unsigned long m68kjit_test_slow_accesses(const struct M68KEngDomain *dom)
{
    return dom->code->stats.slow_accesses;
}

const char *mj_tr_exec_memory_kind(void)
{
    return hjb_runs() ? m68kjit_plat_code_method() : "none";
}

int mj_tr_encoder_self_test(char *message, unsigned long size)
{
    return hjb_encoder_self_test(message, size);
}
#endif

static void hj_free_code(struct HJBackend *b)
{
    code_free(b->code, b->code_bytes);
    mj_free(b->blocks, b->max_blocks * sizeof(*b->blocks));
    mj_free(b->guest_bytes, b->guest_cap);
    mj_free(b->scratch, HJ_SCRATCH_BYTES);
    mj_free(b->trans, hjb_trans_bytes());
    mj_free(b, sizeof(*b) + b->dom->npages * sizeof(*b->marks));
}

/* The code memory, block table, guest-byte store and the glue of a domain,
   shared by its CPUs. */
LONG mj_tr_domain_create(struct M68KEngDomain *dom)
{
    struct HJBackend *b;
    size_t glue;

    if (!hjb_runs())
        return M68KENG_ERR_NOHOST;
    b = mj_alloc(sizeof(*b) + dom->npages * sizeof(*b->marks));
    if (!b)
        return M68KENG_ERR_NOMEM;
    b->dom = dom;
    b->code_bytes = HJ_CODE_BYTES_START;
    b->max_blocks = HJ_MAX_BLOCKS_START;
    b->guest_cap = HJ_GUEST_BYTES_START;
    b->code = code_alloc(b->code_bytes);
    b->blocks = mj_alloc(b->max_blocks * sizeof(*b->blocks));
    b->guest_bytes = mj_alloc(b->guest_cap);
    b->scratch = mj_alloc(HJ_SCRATCH_BYTES);
    b->trans = mj_alloc(hjb_trans_bytes());
    if (!b->code || !b->blocks || !b->guest_bytes || !b->scratch || !b->trans)
    {
        hj_free_code(b);
        return M68KENG_ERR_NOMEM;
    }
    glue = glue_emit(b, b->code);
    if (!glue)
    {
        /* not reachable with these sizes: the glue fits the scratch buffer */
        hj_free_code(b);
        return M68KENG_ERR_NOMEM;
    }
    glue_publish(b, glue);
    b->stats.write_windows = b->stats.icache_syncs = 0;
    dom->code = b;
    return M68KENG_OK;
}

void mj_tr_domain_destroy(struct M68KEngDomain *dom)
{
    if (dom->code)
        hj_free_code(dom->code);
    dom->code = NULL;
}

ULONG mj_tr_code_bytes(const struct M68KEngDomain *dom)
{
    return dom->code ? (ULONG)dom->code->code_bytes : 0;
}

/* Registers as cpu_create leaves them: 0, PC 0, SR 0x2700. */
LONG mj_tr_cpu_create(struct M68KEngCPU *owner)
{
    struct M68KEngDomain *dom = owner->domain;
    struct HJCpu *c = mj_alloc(sizeof(*c));
    struct HJState *st;

    if (!c)
        return M68KENG_ERR_NOMEM;
    c->st_bytes = sizeof(struct HJState) + dom->npages;
    c->st = mj_alloc(c->st_bytes);
    if (!c->st)
    {
        mj_free(c, sizeof(*c));
        return M68KENG_ERR_NOMEM;
    }
    st = c->st;
    c->owner = owner;
    c->b = dom->code;
    st->mem = dom->base;
    st->limit = mj_fast_limit(dom);
    st->slow = (void *)(uintptr_t)slow_access;
    st->backend = c;
    st->marks = c->b->marks;
    st->saved = c->b->guest_bytes;
    st->slice_budget = 1;      /* one block per entry: the run loop counts */
    st->sr_high = (M68KENG_SR_AT_CREATE >> 8) & 0x27u;
    memcpy(st->pages, dom->pages, dom->npages);
    for (ULONG p = 0; p < dom->npages; p++)
        if (c->b->marks[p])
            st->pages[p] |= M68KJIT_PAGE_WRITE_HOST;
    c->next = c->b->cpus;
    c->b->cpus = c;
    owner->tr = c;
    return M68KENG_OK;
}

void mj_tr_cpu_destroy(struct M68KEngCPU *owner)
{
    struct HJCpu *c = owner->tr;
    struct HJCpu **link;

    if (!c)
        return;
    link = &c->b->cpus;
    while (*link != c)
        link = &(*link)->next;
    *link = c->next;
    mj_free(c->st, c->st_bytes);
    mj_free(c, sizeof(*c));
    owner->tr = NULL;
}

ULONG mj_tr_get_reg(const struct M68KEngCPU *owner, ULONG reg)
{
    const struct HJState *st = owner->tr->st;

    if (reg < 8)
        return st->d[reg];
    if (reg < 16)
        return st->a[reg - 8];
    if (reg == M68KENG_REG_PC)
        return st->pc;
    return (ULONG)((st->sr_high << 8 | swap_cv(st->flags)) & M68KENG_SR_DEFINED);
}

/* Version 1.0 has one mode: S set, T and M clear. */
LONG mj_tr_set_reg(struct M68KEngCPU *owner, ULONG reg, ULONG value)
{
    struct HJState *st = owner->tr->st;

    if (reg < 8)
        st->d[reg] = value;
    else if (reg < 16)
        st->a[reg - 8] = value;
    else if (reg == M68KENG_REG_PC)
        st->pc = value;
    else
    {
        if ((value & M68KENG_SR_MODEL_MASK) != M68KENG_SR_MODEL_VALUE)
            return M68KENG_ERR_UNSUPPORTED;
        st->sr_high = (value >> 8) & 0x27u;
        st->flags = swap_cv(value & 0x1Fu);
    }
    return M68KENG_OK;
}

/* A new map generation. Every block was decoded under the old fetch rules:
   an extension word or a later opcode of it may now lie in a READ_HOST
   range, or a fetch that failed may now succeed. The code memory of the
   domain is emptied, with no revalidation by guest bytes, so every CPU of
   the domain translates again under the new map. Counted as a code reset. */
void mj_tr_map_changed(struct M68KEngDomain *dom)
{
    reset_code(dom->code);
}

/* Instructions of the block that start before pc. */
static ULONG count_before(const struct HJBlock *blk, uint32_t pc)
{
    ULONG n = 0;

    while (n < (ULONG)blk->ninsns && blk->pc + blk->starts[n] < pc)
        n++;
    return n;
}

static void mj_exit(struct M68KEngExit *x, ULONG reason, uint32_t pc, ULONG retired)
{
    x->reason = reason;
    x->pc = pc;
    x->retired = retired;
}

static void mj_text(struct M68KEngExit *x, const char *s)
{
    size_t i;

    for (i = 0; s[i] && i + 1 < M68KENG_TEXT_SIZE; i++)
        x->text[i] = s[i];
    x->text[i] = 0;
}

/* ---- FPU at the Line-F instruction boundary --------------------------- */

enum { FP_LONG, FP_SINGLE, FP_EXTENDED, FP_PACKED, FP_WORD, FP_DOUBLE, FP_BYTE };
enum
{
    FP_REG = 0, FP_LOAD = 2, FP_STORE, FP_CONTROL_LOAD, FP_CONTROL_STORE,
    FP_MOVEM_LOAD, FP_MOVEM_STORE
};
enum
{
    FP_MOVE = 0, FP_INT = 0x01, FP_INTRZ = 0x03, FP_SQRT = 0x04,
    FP_SINH = 0x02, FP_LOGNP1 = 0x06, FP_ETOXM1 = 0x08,
    FP_TANH = 0x09, FP_ATAN = 0x0A, FP_ASIN = 0x0C, FP_ATANH = 0x0D,
    FP_SIN = 0x0E, FP_TAN = 0x0F,
    FP_ETOX = 0x10, FP_TWOTOX = 0x11, FP_TENTOX = 0x12,
    FP_LOGN = 0x14, FP_LOG10 = 0x15, FP_LOG2 = 0x16,
    FP_ABS = 0x18, FP_COSH = 0x19, FP_NEG = 0x1A, FP_ACOS = 0x1C, FP_COS = 0x1D,
    FP_GETEXP = 0x1E, FP_GETMAN = 0x1F,
    FP_DIV = 0x20, FP_MOD = 0x21, FP_ADD = 0x22, FP_MUL = 0x23,
    FP_SGLDIV = 0x24, FP_REM = 0x25, FP_SCALE = 0x26, FP_SGLMUL = 0x27,
    FP_SUB = 0x28, FP_SINCOS = 0x30, FP_CMP = 0x38, FP_TST = 0x3A
};
enum { FP_NEAREST, FP_TO_ZERO, FP_DOWN, FP_UP };
enum
{
    FP_BSUN = 0x8000, FP_SNAN = 0x4000, FP_OPERR = 0x2000, FP_OVFL = 0x1000,
    FP_UNFL = 0x0800, FP_DZ = 0x0400, FP_INEX2 = 0x0200, FP_INEX1 = 0x0100, FP_AIOP = 0x80
};
enum { FP_N = 0x08000000, FP_Z = 0x04000000, FP_I = 0x02000000, FP_NAN = 0x01000000 };
#define FP_BIAS 16383
#define FP_INTEGER_BIT (UINT64_C(1) << 63)
#define FP_QUIET_BIT (FP_INTEGER_BIT >> 1)

struct HJFloat
{
    uint64_t sig;
    uint16_t se;
};

struct HJFloatFormat
{
    unsigned fraction;
    int min_exp, max_exp;
};

/* Normalized result before applying the destination exponent limit. */
struct HJFloatIntermediate
{
    uint64_t sig;
    int exponent;
    unsigned sign, tail;
};

static const struct HJFloatFormat fpu_precision[] =
{
    {63, -FP_BIAS, FP_BIAS}, {23, -126, 127}, {52, -1022, 1023}
};
static const struct HJFloatFormat fpu_sgl_format = {23, -FP_BIAS, FP_BIAS};

/* All operands arrive as integer bits. Normalize finite nonzero magnitudes
   for numerical work, allowing the exponent to go below the format limit. */
static int fpu_normalize(uint64_t *sig, int exponent)
{
    while (!(*sig & FP_INTEGER_BIT))
    {
        *sig <<= 1;
        exponent--;
    }
    return exponent;
}

/* Exact widening of binary and signed integer sources. */
static struct HJFloat fpu_decode_scalar(unsigned format, uint64_t bits, unsigned size)
{
    struct HJFloat value;
    int exponent;
    unsigned sign;

    if (format == FP_SINGLE || format == FP_DOUBLE)
    {
        const struct HJFloatFormat *fmt = &fpu_precision[format == FP_SINGLE ? 1 : 2];
        unsigned frac = fmt->fraction;
        unsigned bias = fmt->max_exp;
        unsigned exp = (unsigned)(bits >> frac) & (2 * bias + 1);

        sign = (unsigned)(bits >> (size * 8 - 1));
        value.sig = (bits & ((UINT64_C(1) << frac) - 1)) << (63 - frac);
        if (exp == 2 * bias + 1)
        {
            value.se = (uint16_t)(sign << 15 | 0x7FFF);
            return value;
        }
        exponent = (int)(exp ? exp : 1) - (int)bias;
        if (exp)
            value.sig |= FP_INTEGER_BIT;
    }
    else
    {
        uint64_t modulus = UINT64_C(1) << (size * 8);
        uint64_t magnitude;

        sign = bits >= modulus / 2;
        magnitude = sign ? modulus - bits : bits;

        value.sig = magnitude << (64 - size * 8);
        exponent = size * 8 - 1;
    }

    if (value.sig)
    {
        exponent = fpu_normalize(&value.sig, exponent);
        value.se = (uint16_t)(sign << 15 | (unsigned)(exponent + FP_BIAS));
    }
    else
        value.se = (uint16_t)(sign << 15);
    return value;
}

static int fpu_round_away(unsigned mode, int negative)
{
    return negative ? mode == FP_DOWN : mode == FP_UP;
}

/* Round at the destination quantum. The bits below guard (round and
   sticky) only need to distinguish a tie from a value above it. */
static uint64_t fpu_round_sig(uint64_t sig, unsigned tail, unsigned shift, unsigned mode,
                              int negative, unsigned *status)
{
    uint64_t kept;
    int guard, sticky;

    if (!shift)
    {
        kept = sig;
        guard = (tail & 4) != 0;
        sticky = (tail & 3) != 0;
    }
    else
    {
        uint64_t bit = shift <= 64 ? UINT64_C(1) << (shift - 1) : 0;

        kept = shift < 64 ? sig >> shift : 0;
        guard = (sig & bit) != 0;
        sticky = tail != 0 || (sig & (bit - 1)) != 0;
    }
    if (!guard && !sticky)
        return kept;
    *status |= FP_INEX2;
    if (mode == FP_NEAREST)
        return kept + (guard && (sticky || (kept & 1)));
    return kept + fpu_round_away(mode, negative);
}

static int fpu_special(struct HJFloat value)
{
    return (value.se & 0x7FFF) == 0x7FFF;
}

static int fpu_is_nan(struct HJFloat value)
{
    return fpu_special(value) && (value.sig & ~FP_INTEGER_BIT);
}

static struct HJFloat fpu_quiet(struct HJFloat value, unsigned *status)
{
    if (fpu_is_nan(value) && !(value.sig & FP_QUIET_BIT))
    {
        value.sig |= FP_QUIET_BIT;
        *status |= FP_SNAN;
    }
    return value;
}

/* Keep the result in extended fields. A narrow subnormal has its
   destination's minimum exponent and a clear explicit integer bit. */
static struct HJFloat fpu_round_finite(uint64_t sig, unsigned tail, int exponent, unsigned sign,
                                      const struct HJFloatFormat *fmt, unsigned mode,
                                      unsigned *status, struct HJFloatIntermediate *intermediate)
{
    unsigned low_bits = 63 - fmt->fraction;
    unsigned shift = low_bits;
    uint64_t limit = UINT64_MAX >> low_bits;

    *intermediate = (struct HJFloatIntermediate){sig, exponent, sign, tail};
    if (exponent < fmt->min_exp)
    {
        *status |= FP_UNFL;
        shift += fmt->min_exp - exponent;
        exponent = fmt->min_exp;
    }
    sig = fpu_round_sig(sig, tail, shift, mode, sign != 0, status);
    if (sig > limit || (!shift && !sig))
    {
        sig = shift ? sig >> 1 : FP_INTEGER_BIT;
        exponent++;
    }
    if (exponent > fmt->max_exp)
    {
        *status |= FP_OVFL | FP_INEX2;
        if (mode == FP_NEAREST || fpu_round_away(mode, sign != 0))
            return (struct HJFloat){0, (uint16_t)(sign | 0x7FFF)};
        /* The 040 FPSP uses full extended precision for the finite
           saturation result of FSGLMUL and FSGLDIV. */
        if (fmt == &fpu_sgl_format)
            return (struct HJFloat){UINT64_MAX, (uint16_t)(sign | 0x7FFE)};
        sig = limit;
        exponent = fmt->max_exp;
    }
    return (struct HJFloat){sig << low_bits, (uint16_t)(sign | (sig ? exponent + FP_BIAS : 0))};
}

static struct HJFloat fpu_round_float(struct HJFloat value, const struct HJFloatFormat *fmt,
                                      unsigned mode, unsigned *status, struct HJFloatIntermediate *intermediate)
{
    unsigned sign = value.se & 0x8000;
    int exponent = (value.se & 0x7FFF) - FP_BIAS;

    if (fpu_special(value))
        return fpu_quiet(value, status);
    if (!value.sig)
        return (struct HJFloat){0, (uint16_t)sign};
    exponent = fpu_normalize(&value.sig, exponent);
    return fpu_round_finite(value.sig, 0, exponent, sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_dyadic_nan(struct HJFloat dst, struct HJFloat src, unsigned *status)
{
    /* Check both operands for signaling, with destination payload priority. */
    dst = fpu_quiet(dst, status);
    src = fpu_quiet(src, status);
    return fpu_is_nan(dst) ? dst : src;
}

static struct HJFloat fpu_invalid(unsigned *status)
{
    *status |= FP_OPERR;
    return (struct HJFloat){UINT64_MAX, 0x7FFF};
}

static int fpu_magnitude_exp(struct HJFloat *value)
{
    int exponent = (value->se & 0x7FFF) - FP_BIAS;

    if (fpu_special(*value))
    {
        value->sig = 0;  /* Both encodings of infinity compare equal. */
        return exponent;
    }
    if (!value->sig)
        return -FP_BIAS - 64;  /* Less than even the least extended denormal. */
    return fpu_normalize(&value->sig, exponent);
}

/* The defined MC68881/MC68882 ROM selectors (FMOVECR instruction table).
   These are the mathematical values truncated to 64 bits, with guard,
   round and sticky bits for rounding once to the FPCR destination.
   The powers use exact integers, including those above the extended
   significand's capacity. The zero selector is handled separately. */
enum { FP_ROM_ZERO = 0x0F };
static const struct
{
    uint64_t sig;
    int exponent;
    unsigned tail;
} fpu_rom[] =
{
    [0x00] = {UINT64_C(0xC90FDAA22168C234),     1, 7}, /* pi */
    [0x0B] = {UINT64_C(0x9A209A84FBCFF798),    -2, 5}, /* log10(2) */
    [0x0C] = {UINT64_C(0xADF85458A2BB4A9A),     1, 5}, /* e */
    [0x0D] = {UINT64_C(0xB8AA3B295C17F0BB),     0, 5}, /* log2(e) */
    [0x0E] = {UINT64_C(0xDE5BD8A937287195),    -2, 1}, /* log10(e) */
    [0x30] = {UINT64_C(0xB17217F7D1CF79AB),    -1, 7}, /* ln(2) */
    [0x31] = {UINT64_C(0x935D8DDDAAA8AC16),     1, 7}, /* ln(10) */
    [0x32] = {UINT64_C(0x8000000000000000),     0, 0}, /* 10^0 */
    [0x33] = {UINT64_C(0xA000000000000000),     3, 0}, /* 10^1 */
    [0x34] = {UINT64_C(0xC800000000000000),     6, 0}, /* 10^2 */
    [0x35] = {UINT64_C(0x9C40000000000000),    13, 0}, /* 10^4 */
    [0x36] = {UINT64_C(0xBEBC200000000000),    26, 0}, /* 10^8 */
    [0x37] = {UINT64_C(0x8E1BC9BF04000000),    53, 0}, /* 10^16 */
    [0x38] = {UINT64_C(0x9DC5ADA82B70B59D),   106, 7}, /* 10^32 */
    [0x39] = {UINT64_C(0xC2781F49FFCFA6D5),   212, 1}, /* 10^64 */
    [0x3A] = {UINT64_C(0x93BA47C980E98CDF),   425, 7}, /* 10^128 */
    [0x3B] = {UINT64_C(0xAA7EEBFB9DF9DE8D),   850, 7}, /* 10^256 */
    [0x3C] = {UINT64_C(0xE319A0AEA60E91C6),  1700, 7}, /* 10^512 */
    [0x3D] = {UINT64_C(0xC976758681750C17),  3401, 3}, /* 10^1024 */
    [0x3E] = {UINT64_C(0x9E8B3B5DC53D5DE4),  6803, 5}, /* 10^2048 */
    [0x3F] = {UINT64_C(0xC46052028A20979A), 13606, 7}  /* 10^4096 */
};

static struct HJFloat fpu_movecr(unsigned selector, const struct HJFloatFormat *fmt,
                                unsigned mode, unsigned *status,
                                struct HJFloatIntermediate *intermediate)
{
    if (selector == FP_ROM_ZERO)
        return (struct HJFloat){0};
    return fpu_round_finite(fpu_rom[selector].sig, fpu_rom[selector].tail,
                            fpu_rom[selector].exponent, 0, fmt, mode, status, intermediate);
}

/* Unsigned fixed point with eight fractional words and one integer word,
   least significant first. All operations below truncate toward zero. */
enum { FP_FIXED_FRAC = 8, FP_FIXED_WORDS = FP_FIXED_FRAC + 1, FP_FIXED_ERROR = 2048 };
struct HJFixed
{
    uint32_t word[FP_FIXED_WORDS];
};

#include "m68kjit_fpu_trig_table.h"

static const struct HJFixed fpu_fixed_one = {{[FP_FIXED_FRAC] = 1}};
/* Floors of ln(2) and 1/ln(2) times 2^256. */
static const struct HJFixed fpu_fixed_ln2 =
{{
    0x8BAAFA2Bu, 0x8A0D175Bu, 0x7298B62Du, 0x40F34326u,
    0x03F2F6AFu, 0xC9E3B398u, 0xD1CF79ABu, 0xB17217F7u
}};
static const struct HJFixed fpu_fixed_log2e =
{{
    0xA342648Fu, 0x164A2CD9u, 0xBAD2B4B1u, 0xD6AEF551u,
    0xD23A7D11u, 0x7D0FFDA0u, 0xB82FE177u, 0x71547652u, 1
}};

/* Floors at 256 fraction bits. Sum 2*atanh(t) through t^299/299,
   with the omitted part bounded by 2*t^301/(301*(1-t*t)).
   Use t=1/3 for ln(2) and t=1/9 for ln(5/4). With
   ln(10) = 3*ln(2) + ln(5/4), divide the rational bounds to obtain
   ln(10)/ln(2), 1/ln(10) and the existing 1/ln(2) above. */
static const struct HJFixed fpu_fixed_log2ten =
{{
    0x0B9E1674u, 0x46DAB202u, 0xDECEB53Au, 0x65B157F8u,
    0x36BF6D33u, 0x24AFDBFDu, 0x346E2BF9u, 0x5269E12Fu, 3
}};
static const struct HJFixed fpu_fixed_log10e =
{{
    0x7BC7529Eu, 0x1D1F96A2u, 0x22E4D101u, 0x1F71A301u,
    0xD699EE19u, 0x9AADD557u, 0x9B9438CAu, 0x6F2DEC54u
}};

static struct HJFixed fpu_fixed_add(struct HJFixed a, struct HJFixed b)
{
    uint64_t sum = 0;

    for (unsigned i = 0; i < FP_FIXED_WORDS; i++)
    {
        sum = (sum >> 32) + a.word[i] + b.word[i];
        a.word[i] = (uint32_t)sum;
    }
    return a;
}

/* a >= b */
static struct HJFixed fpu_fixed_sub(struct HJFixed a, struct HJFixed b)
{
    uint64_t difference = 0;

    for (unsigned i = 0; i < FP_FIXED_WORDS; i++)
    {
        difference = (uint64_t)a.word[i] - b.word[i] - (difference >> 63);
        a.word[i] = (uint32_t)difference;
    }
    return a;
}

static struct HJFixed fpu_fixed_mul(struct HJFixed a, struct HJFixed b)
{
    uint32_t product[2 * FP_FIXED_WORDS] = {0};

    for (unsigned i = 0; i < FP_FIXED_WORDS; i++)
    {
        uint64_t sum = 0;

        for (unsigned j = 0; j < FP_FIXED_WORDS; j++)
        {
            sum = (sum >> 32) + (uint64_t)a.word[i] * b.word[j] + product[i + j];
            product[i + j] = (uint32_t)sum;
        }
        product[i + FP_FIXED_WORDS] = (uint32_t)(sum >> 32);
    }
    memcpy(a.word, product + FP_FIXED_FRAC, sizeof(a.word));
    return a;
}

static struct HJFixed fpu_fixed_div_small(struct HJFixed a, unsigned divisor)
{
    uint64_t rem = 0;

    for (unsigned i = FP_FIXED_WORDS; i-- > 0;)
    {
        uint64_t digit = (rem << 32) | a.word[i];

        a.word[i] = (uint32_t)(digit / divisor);
        rem = digit % divisor;
    }
    return a;
}

static struct HJFixed fpu_fixed_log_series(struct HJFixed y)
{
    struct HJFixed square = fpu_fixed_mul(y, y);
    struct HJFixed sum = y, term = y;

    for (unsigned odd = 3; odd <= 167; odd += 2)
    {
        term = fpu_fixed_mul(term, square);
        sum = fpu_fixed_add(sum, fpu_fixed_div_small(term, odd));
    }
    return fpu_fixed_add(sum, sum);
}

static struct HJFixed fpu_fixed_log_fraction(uint64_t sig)
{
    /* For m = sig / 2^63, ln(m) = 2 * atanh((m - 1) / (m + 1)). */
    __uint128_t denominator = (__uint128_t)sig + FP_INTEGER_BIT;
    __uint128_t remainder = sig - FP_INTEGER_BIT;
    struct HJFixed y = {{0}};

    for (unsigned i = 32 * FP_FIXED_FRAC; i-- > 0;)
    {
        remainder <<= 1;
        if (remainder >= denominator)
        {
            remainder -= denominator;
            y.word[i / 32] |= UINT32_C(1) << (i % 32);
        }
    }
    return fpu_fixed_mul(fpu_fixed_log_series(y), fpu_fixed_log2e);
}

static struct HJFixed fpu_fixed_exp_fraction(struct HJFixed fraction)
{
    struct HJFixed z = fpu_fixed_mul(fraction, fpu_fixed_ln2);
    struct HJFixed term = fpu_fixed_one, sum = term;

    for (unsigned i = 1; i <= 56; i++)
    {
        term = fpu_fixed_div_small(fpu_fixed_mul(term, z), i);
        sum = fpu_fixed_add(sum, term);
    }
    return sum;
}

/* All of these scaled magnitudes have at least three words below the
   word containing the leading bit. */
static struct HJFloat fpu_fixed_round(struct HJFixed magnitude, int sticky, int scale,
                                     unsigned sign, const struct HJFloatFormat *fmt, unsigned mode,
                                     unsigned *status, struct HJFloatIntermediate *intermediate)
{
    unsigned i = FP_FIXED_FRAC;
    unsigned lead;
    __uint128_t bits;
    int exponent;

    while (!magnitude.word[i])
        i--;
    lead = __builtin_clz(magnitude.word[i]);
    exponent = scale + (int)i * 32 + 31 - (int)lead - 32 * FP_FIXED_FRAC;
    bits = (__uint128_t)magnitude.word[i] << 96 | (__uint128_t)magnitude.word[i - 1] << 64 |
           (__uint128_t)magnitude.word[i - 2] << 32 | magnitude.word[i - 3];
    bits <<= lead;
    if (!sticky)
    {
        sticky = ((uint64_t)bits << 2) != 0;
        for (unsigned j = 0; j < i - 3; j++)
            sticky |= magnitude.word[j] != 0;
    }
    return fpu_round_finite((uint64_t)(bits >> 64), (unsigned)sticky | (unsigned)((bits >> 61) & 6),
                            exponent, sign, fmt, mode, status, intermediate);
}

static struct HJFixed fpu_fixed_shift(struct HJFixed a, int shift)
{
    struct HJFixed result = {{0}};
    unsigned bits = (unsigned)shift & 31;
    int words = (shift - (int)bits) / 32;

    for (int i = 0; i < FP_FIXED_WORDS; i++)
    {
        int src = i - words;

        if (src >= 0 && src < FP_FIXED_WORDS)
            result.word[i] = a.word[src] << bits;
        if (bits && src > 0 && src <= FP_FIXED_WORDS)
            result.word[i] |= a.word[src - 1] >> (32 - bits);
    }
    return result;
}

static struct HJFloat fpu_fixed_enclosure(struct HJFixed low, struct HJFixed width, int open,
                                         int scale, unsigned sign, const struct HJFloatFormat *fmt,
                                         unsigned mode, unsigned *status,
                                         struct HJFloatIntermediate *intermediate)
{
    struct HJFixed high = fpu_fixed_add(low, width);
    unsigned low_status = 0, high_status = 0;
    struct HJFloatIntermediate high_intermediate;
    struct HJFloat a = fpu_fixed_round(low, 1, scale, sign, fmt, mode, &low_status, intermediate);
    struct HJFloat b;

    /* A set sticky bit rounds from above its argument. For a strict
       upper bound, approach from inside the last fixed-point cell.
       The magnitudes are >= 2^-100 before scaling, so every reachable
       rounding or tininess boundary is on the fixed-point grid. */
    if (open)
        high = fpu_fixed_sub(high, (struct HJFixed){{1}});
    b = fpu_fixed_round(high, 1, scale, sign, fmt, mode, &high_status, &high_intermediate);

    if (a.sig == b.sig && a.se == b.se && low_status == high_status)
    {
        *status |= low_status;
        return a;
    }
    /* If the enclosure straddles a rounding boundary its width is
       still less than one destination step. Round its midpoint. */
    return fpu_fixed_round(fpu_fixed_add(low, fpu_fixed_shift(width, -1)), !open,
                           scale, sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_fixed_interval(struct HJFixed low, int scale, unsigned sign,
                                        const struct HJFloatFormat *fmt, unsigned mode,
                                        unsigned *status, struct HJFloatIntermediate *intermediate)
{
    /* Error in units of 2^-256. For log, y <= 1/3 bounds the error
       in each successive odd power by two units. Division costs one
       more, and the 84-term tail contributes less than one unit.
       Doubling the series and multiplying by log2(e) costs fewer
       than 800 units in all. For exp, z < 0.7 has error < 2 units,
       each of 56 terms has error < 4 units, and the tail is < 1 unit. */
    return fpu_fixed_enclosure(low, (struct HJFixed){{FP_FIXED_ERROR}}, 0, scale, sign,
                               fmt, mode, status, intermediate);
}

static struct HJFloat fpu_log2(struct HJFloat src, const struct HJFloatFormat *fmt,
                              unsigned mode, unsigned *status,
                              struct HJFloatIntermediate *intermediate)
{
    unsigned sign = src.se & 0x8000;
    int exponent;
    struct HJFixed integer = {{0}}, fraction;

    if (fpu_is_nan(src))
        return fpu_quiet(src, status);
    if (!fpu_special(src) && !src.sig)
    {
        *status |= FP_DZ;
        return (struct HJFloat){0, 0xFFFF};
    }
    if (sign)
        return fpu_invalid(status);
    if (fpu_special(src))
        return (struct HJFloat){0, 0x7FFF};

    exponent = fpu_magnitude_exp(&src);
    if (src.sig == FP_INTEGER_BIT)
        return fpu_round_float(fpu_decode_scalar(FP_LONG, (uint32_t)exponent, 4),
                               fmt, mode, status, intermediate);

    fraction = fpu_fixed_log_fraction(src.sig);
    if (exponent >= 0)
    {
        integer.word[FP_FIXED_FRAC] = (unsigned)exponent;
        return fpu_fixed_interval(fpu_fixed_add(integer, fraction), 0, 0,
                                  fmt, mode, status, intermediate);
    }
    integer.word[FP_FIXED_FRAC] = (unsigned)-exponent;
    fraction = fpu_fixed_add(fraction, (struct HJFixed){{FP_FIXED_ERROR}});
    return fpu_fixed_interval(fpu_fixed_sub(integer, fraction), 0, 0x8000,
                              fmt, mode, status, intermediate);
}

static struct HJFloat fpu_twotox(struct HJFloat src, const struct HJFloatFormat *fmt,
                                unsigned mode, unsigned *status,
                                struct HJFloatIntermediate *intermediate)
{
    unsigned negative = src.se >> 15;
    int exponent, integer;
    unsigned offset;
    __uint128_t bits;
    struct HJFixed fraction = {{0}};

    if (fpu_is_nan(src))
        return fpu_quiet(src, status);
    if (fpu_special(src))
        return negative ? (struct HJFloat){0} : (struct HJFloat){0, 0x7FFF};
    if (!src.sig)
        return (struct HJFloat){FP_INTEGER_BIT, FP_BIAS};

    exponent = fpu_magnitude_exp(&src);
    if (exponent >= 15)
    {
        int far_exp = negative ? fmt->min_exp - (int)fmt->fraction - 2 : fmt->max_exp + 1;

        return fpu_round_finite(FP_INTEGER_BIT, 1, far_exp, 0, fmt, mode, status, intermediate);
    }
    /* For |x| < 2^-65, 2^x lies closer to 1 than to the midpoint on
       either side, even in extended precision. It is still inexact. */
    if (exponent < -65)
        return fpu_round_finite(negative ? UINT64_MAX : FP_INTEGER_BIT, negative ? 7 : 1,
                                -(int)negative, 0, fmt, mode, status, intermediate);

    /* Place the input bits exactly, then split x = integer + fraction
       with 0 <= fraction < 1, also for negative x. */
    offset = 32 * FP_FIXED_FRAC + exponent - 63;
    bits = (__uint128_t)src.sig << (offset % 32);
    for (unsigned i = offset / 32; bits; i++, bits >>= 32)
        fraction.word[i] = (uint32_t)bits;
    integer = (int)fraction.word[FP_FIXED_FRAC];
    fraction.word[FP_FIXED_FRAC] = 0;
    if (negative)
        integer = -integer;
    if (!memcmp(fraction.word, (const uint32_t[FP_FIXED_WORDS]){0}, sizeof(fraction.word)))
        return fpu_round_finite(FP_INTEGER_BIT, 0, integer, 0, fmt, mode, status, intermediate);
    if (negative)
    {
        integer--;
        fraction = fpu_fixed_sub(fpu_fixed_one, fraction);
    }
    return fpu_fixed_interval(fpu_fixed_exp_fraction(fraction), integer, 0,
                              fmt, mode, status, intermediate);
}

static struct HJFixed fpu_fixed_significand(uint64_t sig)
{
    return (struct HJFixed){{
        [FP_FIXED_FRAC - 2] = (uint32_t)(sig << 1),
        [FP_FIXED_FRAC - 1] = (uint32_t)(sig >> 31),
        [FP_FIXED_FRAC] = (uint32_t)(sig >> 63)
    }};
}

static int fpu_fixed_cmp(struct HJFixed a, struct HJFixed b)
{
    for (unsigned i = FP_FIXED_WORDS; i-- > 0;)
        if (a.word[i] != b.word[i])
            return a.word[i] > b.word[i] ? 1 : -1;
    return 0;
}

static int fpu_fixed_exponent(struct HJFixed a)
{
    unsigned i = FP_FIXED_FRAC;

    while (!a.word[i])
        i--;
    return ((int)i - FP_FIXED_FRAC) * 32 + 31 - __builtin_clz(a.word[i]);
}

/* For 0 <= numerator < denominator <= 3, successive binary digits
   give the floor of their quotient in units of 2^-256. */
static struct HJFixed fpu_fixed_ratio(struct HJFixed numerator, struct HJFixed denominator)
{
    struct HJFixed ratio = {{0}};

    for (unsigned i = 32 * FP_FIXED_FRAC; i-- > 0;)
    {
        numerator = fpu_fixed_add(numerator, numerator);
        if (fpu_fixed_cmp(numerator, denominator) >= 0)
        {
            numerator = fpu_fixed_sub(numerator, denominator);
            ratio.word[i / 32] |= UINT32_C(1) << (i % 32);
        }
    }
    return ratio;
}

static struct HJFloat fpu_fixed_center(struct HJFixed center, unsigned radius, int scale,
                                      unsigned sign, const struct HJFloatFormat *fmt,
                                      unsigned mode, unsigned *status,
                                      struct HJFloatIntermediate *intermediate)
{
    struct HJFixed low = fpu_fixed_sub(center, (struct HJFixed){{radius}});

    *status |= FP_INEX2;
    return fpu_fixed_enclosure(low, (struct HJFixed){{2 * radius}}, 1, scale, sign,
                               fmt, mode, status, intermediate);
}

static struct HJFloat fpu_fixed_adjacent(struct HJFixed anchor, int width_exp, int above,
                                        int scale, unsigned sign, const struct HJFloatFormat *fmt,
                                        unsigned mode, unsigned *status,
                                        struct HJFloatIntermediate *intermediate)
{
    struct HJFixed width = fpu_fixed_shift(fpu_fixed_one, width_exp);
    struct HJFixed low = above ? anchor : fpu_fixed_sub(anchor, width);

    *status |= FP_INEX2;
    return fpu_fixed_enclosure(low, width, 1, scale, sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_small_trans(struct HJFloat src, int exponent, int exponential,
                                     const struct HJFloatFormat *fmt, unsigned mode,
                                     unsigned *status, struct HJFloatIntermediate *intermediate)
{
    unsigned sign = src.se & 0x8000;
    int alternating = exponential ? sign != 0 : sign == 0;
    struct HJFixed m = fpu_fixed_significand(src.sig);
    struct HJFixed a, term = fpu_fixed_one, sum = term;

    /* With a = |x| < 2^-128, the scaled correction has known sign
       and magnitude < m*a/(2*(1-a)) < 2^-127. */
    if (exponent < -128)
        return fpu_fixed_adjacent(m, -127, !alternating, exponent, sign, fmt, mode,
                                  status, intermediate);

    /* Factor |x| out of expm1 or log1p and leave its exponent for the
       final rounding. Here a < 1/4 is represented exactly. In units
       of 2^-256, the ln series powers lose < 4/3 per term, and the
       extra division costs < 1. In the exp recurrence the previous
       error is multiplied by a/(k+1), plus < 1/(k+1) + 1 in new
       error, giving < 2 per term. The tail after k=128 is < 1 for
       either series by the geometric bound. Summation is exact.
       Multiplying by m < 2 and truncating costs < 1024 in total. */
    a = fpu_fixed_shift(m, exponent);
    for (unsigned k = 1; k <= 128; k++)
    {
        struct HJFixed coeff;

        term = fpu_fixed_mul(term, a);
        coeff = fpu_fixed_div_small(term, k + 1);
        if (exponential)
            term = coeff;
        if (alternating && (k & 1))
            sum = fpu_fixed_sub(sum, coeff);
        else
            sum = fpu_fixed_add(sum, coeff);
    }
    return fpu_fixed_center(fpu_fixed_mul(m, sum), 1024, exponent, sign,
                            fmt, mode, status, intermediate);
}

/* 10^n = 5^n * 2^n. Through n=27 the odd factor fits in 64 bits.
   The next odd factor takes 66 bits, and the bit length only grows. */
static struct HJFloat fpu_ten_power(unsigned n, uint64_t five)
{
    unsigned shift = __builtin_clzll(five);

    return (struct HJFloat){five << shift, (uint16_t)(FP_BIAS + n + 63 - shift)};
}

static int fpu_ten_exponent(struct HJFloat src, int exponent)
{
    uint64_t five = 1;

    for (unsigned n = 1; n <= 27; n++)
    {
        five *= 5;
        struct HJFloat power = fpu_ten_power(n, five);
        int power_exp = (int)power.se - FP_BIAS;

        if (power_exp > exponent)
            break;
        if (power_exp == exponent && power.sig == src.sig)
            return (int)n;
    }
    return 0;
}

static int fpu_exact_tentox(struct HJFloat *src, int exponent)
{
    uint64_t five = 1;
    unsigned n;

    if ((src->se & 0x8000) || exponent < 0 || exponent > 4 ||
        (src->sig & (UINT64_MAX >> (exponent + 1))))
        return 0;
    n = (unsigned)(src->sig >> (63 - exponent));
    if (n > 27)
        return 0;
    for (unsigned i = 0; i < n; i++)
        five *= 5;
    *src = fpu_ten_power(n, five);
    return 1;
}

static struct HJFloat fpu_exp_limit(const struct HJFloatFormat *fmt, unsigned mode, int tiny,
                                   unsigned *status, struct HJFloatIntermediate *intermediate)
{
    int exponent = tiny ? fmt->min_exp - (int)fmt->fraction - 2 : fmt->max_exp + 1;

    return fpu_round_finite(FP_INTEGER_BIT, 1, exponent, 0, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_exp_reduced(struct HJFixed x, unsigned operation, int negative,
                                     const struct HJFloatFormat *fmt, unsigned mode,
                                     unsigned *status, struct HJFloatIntermediate *intermediate)
{
    struct HJFixed y = fpu_fixed_mul(x, operation == FP_TENTOX ? fpu_fixed_log2ten :
                                    fpu_fixed_log2e);
    int minus_one = operation == FP_ETOXM1;
    int n = (int)y.word[FP_FIXED_FRAC];
    int scale = negative ? -n - 1 : n;
    struct HJFixed fraction = y, result;

    /* The floor of |x|*log2(e) here is a strict lower bound on
       the exact reduced argument, so e^x < 2^-66 in this case. */
    if (minus_one && negative && n >= 66)
        return fpu_fixed_adjacent(fpu_fixed_one, -66, 0, 0, 0x8000, fmt, mode,
                                  status, intermediate);
    if (!minus_one && negative && n >= -fmt->min_exp + (int)fmt->fraction + 2)
        return fpu_exp_limit(fmt, mode, 1, status, intermediate);
    if (!negative && n > fmt->max_exp + minus_one)
        return fpu_exp_limit(fmt, mode, 0, status, intermediate);

    /* The reduction uses the integer part of the computed y. The
       identity holds with this n even if the exact y crosses n+1.
       In units of 2^-256 the error in y is < |x|+1 <= 16385.
       The derivative of the scaled power of two is < 2 throughout
       that interval. Multiplying the fraction by ln(2) loses < 2
       units, then the exp series to degree 56 costs < 225 by the bound
       above. The subtraction for expm1 adds at most one unit from
       a binary shift, and for negative x it reduces the prior error
       by 2^scale. The total is < 65536 units in all cases. */
    fraction.word[FP_FIXED_FRAC] = 0;
    if (negative)
        fraction = fpu_fixed_sub(fpu_fixed_one, fraction);
    result = fpu_fixed_exp_fraction(fraction);
    if (minus_one && negative)
    {
        result = fpu_fixed_sub(fpu_fixed_one, fpu_fixed_shift(result, scale));
        scale = 0;
    }
    else if (minus_one)
        result = fpu_fixed_sub(result, fpu_fixed_shift(fpu_fixed_one, -scale));
    return fpu_fixed_center(result, 65536, scale, minus_one && negative ? 0x8000 : 0,
                            fmt, mode, status, intermediate);
}

static struct HJFloat fpu_exponential(struct HJFloat src, unsigned operation,
                                     const struct HJFloatFormat *fmt, unsigned mode,
                                     unsigned *status, struct HJFloatIntermediate *intermediate)
{
    int negative = src.se >> 15;
    int minus_one = operation == FP_ETOXM1;
    int exponent;

    if (fpu_is_nan(src))
        return fpu_quiet(src, status);
    if (fpu_special(src))
    {
        if (negative)
            return minus_one ? (struct HJFloat){FP_INTEGER_BIT, 0xBFFF} : (struct HJFloat){0};
        return (struct HJFloat){0, 0x7FFF};
    }
    if (!src.sig)
        return minus_one ? (struct HJFloat){0, (uint16_t)(src.se & 0x8000)} :
                           (struct HJFloat){FP_INTEGER_BIT, FP_BIAS};

    exponent = fpu_magnitude_exp(&src);
    if (minus_one && exponent < -2)
        return fpu_small_trans(src, exponent, 1, fmt, mode, status, intermediate);
    /* Both log2(e) and log2(10) exceed 4/3. At |x| >= 2^14 this
       puts the binary exponent outside the extended range and,
       for negative x, below -16448 (a quarter of its least quantum).
       For expm1 the latter gives -1 + e^x. */
    if (exponent >= 14)
    {
        if (minus_one && negative)
            return fpu_fixed_adjacent(fpu_fixed_one, -66, 0, 0, 0x8000, fmt, mode,
                                      status, intermediate);
        return fpu_exp_limit(fmt, mode, negative, status, intermediate);
    }
    /* At |x| < 2^-68 the derivative of either exponential is
       bounded by ln(10)*10^(2^-68) < 4. The difference from one
       has the sign of x and is less than 2^-66 in magnitude. */
    if (exponent < -68)
        return fpu_fixed_adjacent(fpu_fixed_one, -66, !negative, 0, 0, fmt, mode,
                                  status, intermediate);
    if (operation == FP_TENTOX && fpu_exact_tentox(&src, exponent))
        return fpu_round_float(src, fmt, mode, status, intermediate);
    return fpu_exp_reduced(fpu_fixed_shift(fpu_fixed_significand(src.sig), exponent),
                           operation, negative, fmt, mode, status, intermediate);
}

/* Form 1+x at scale 2^k, then normalize. For negative x or k=0 the
   addition/subtraction is exact, including x next to -1. Otherwise
   forming 2^-k and a possible right shift each lose < one unit of
   2^-256 in the normalized significand. */
static struct HJFixed fpu_fixed_log1p_arg(struct HJFixed m, int *exponent, int negative)
{
    int k = *exponent > 0 ? *exponent : 0;
    struct HJFixed one = fpu_fixed_shift(fpu_fixed_one, -k);
    struct HJFixed x = fpu_fixed_shift(m, *exponent - k);
    struct HJFixed sum = negative ? fpu_fixed_sub(one, x) : fpu_fixed_add(one, x);
    int adjustment = fpu_fixed_exponent(sum);

    *exponent = k + adjustment;
    return fpu_fixed_shift(sum, -adjustment);
}

static struct HJFixed fpu_fixed_ln(struct HJFixed m, int exponent)
{
    struct HJFixed one = fpu_fixed_one, delta, fraction, integer = {{0}};

    /* In [1/2,2), use |x-1| directly. In particular ln(x) for
       x just below one never subtracts two approximations to ln(2).
       Elsewhere use |exponent*ln(2) + ln(m)| with m in [1,2). */
    if (exponent == -1)
    {
        m = fpu_fixed_shift(m, -1);
        delta = fpu_fixed_sub(one, m);
    }
    else
        delta = fpu_fixed_sub(m, one);
    fraction = fpu_fixed_log_series(fpu_fixed_ratio(delta, fpu_fixed_add(m, one)));
    if (exponent == -1 || exponent == 0)
        return fraction;
    integer.word[FP_FIXED_FRAC] = (unsigned)(exponent < 0 ? -exponent : exponent);
    integer = fpu_fixed_mul(integer, fpu_fixed_ln2);
    return exponent < 0 ? fpu_fixed_sub(integer, fraction) : fpu_fixed_add(integer, fraction);
}

static struct HJFloat fpu_logarithm(struct HJFloat src, unsigned operation,
                                   const struct HJFloatFormat *fmt, unsigned mode,
                                   unsigned *status, struct HJFloatIntermediate *intermediate)
{
    int plus_one = operation == FP_LOGNP1;
    int negative = src.se >> 15;
    struct HJFixed magnitude;
    int exponent;

    if (fpu_is_nan(src))
        return fpu_quiet(src, status);
    if (fpu_special(src))
        return negative ? fpu_invalid(status) : (struct HJFloat){0, 0x7FFF};
    if (!src.sig && plus_one)
        return (struct HJFloat){0, (uint16_t)(src.se & 0x8000)};
    if (negative && !plus_one && src.sig)
        return fpu_invalid(status);
    exponent = fpu_magnitude_exp(&src);
    if (plus_one && negative && (exponent > 0 || (exponent == 0 && src.sig > FP_INTEGER_BIT)))
        return fpu_invalid(status);
    if (!src.sig || (plus_one && negative && exponent == 0))
    {
        *status |= FP_DZ;
        return (struct HJFloat){0, 0xFFFF};
    }
    if (plus_one && exponent < -2)
        return fpu_small_trans(src, exponent, 0, fmt, mode, status, intermediate);
    if (!plus_one && exponent == 0 && src.sig == FP_INTEGER_BIT)
        return (struct HJFloat){0};
    if (operation == FP_LOG10)
    {
        int n = fpu_ten_exponent(src, exponent);

        if (n)
            return fpu_decode_scalar(FP_LONG, (uint32_t)n, 4);
    }

    magnitude = fpu_fixed_significand(src.sig);
    if (plus_one)
        magnitude = fpu_fixed_log1p_arg(magnitude, &exponent, negative);
    magnitude = fpu_fixed_ln(magnitude, exponent);
    if (operation == FP_LOG10)
        magnitude = fpu_fixed_mul(magnitude, fpu_fixed_log10e);
    /* In units of 2^-256 the atanh series costs < 512 (the
       division, odd powers and tail as in fpu_fixed_interval).
       The log1p input reduction costs < 2 since d ln(m)/dm <= 1
       for the normalized m. The floor of ln(2) costs < |exponent|,
       at most 16446, and the add/subtract is exact. Thus ln has
       error < 17000. For log10 the extra multiplication costs
       < 17000/2 + 2^14 + 1 since log10(e) < 1/2 and |ln(x)| < 2^14.
       All three errors are strictly below 32768 units. */
    return fpu_fixed_center(magnitude, 32768, 0, exponent < 0 ? 0x8000 : 0,
                            fmt, mode, status, intermediate);
}

static struct HJFloat fpu_trig_center(struct HJFixed center, int error, int scale,
                                      unsigned sign, const struct HJFloatFormat *fmt, unsigned mode,
                                      unsigned *status, struct HJFloatIntermediate *intermediate)
{
    struct HJFixed radius = fpu_fixed_shift(fpu_fixed_one, error);

    *status |= FP_INEX2;
    return fpu_fixed_enclosure(fpu_fixed_sub(center, radius), fpu_fixed_add(radius, radius), 1,
                               scale, sign, fmt, mode, status, intermediate);
}

static uint32_t fpu_reduce_word(const uint32_t *product, unsigned bit)
{
    unsigned limb = bit / 32, shift = bit % 32;

    return (uint32_t)(((uint64_t)product[limb + 1] << 32 | product[limb]) >> shift);
}

/* For |x| >= 1/2, let D = table bits + 63 - exponent. The product sig*C
   at scale 2^-D approximates |x|*2/pi within 2^-448. No integer part
   above bit D+1 is needed. The chosen n need only be within 1/2 + 2^-448
   of |x|*2/pi, since the quadrant identities hold for either n at a tie.

   The table generator certifies cancellation with integer arithmetic.
   For each D it takes the 192-bit prefix A/2^192 of frac(C/2^D).
   If |q*A/2^192 - p| <= 2^-96 for q < 2^64, then p/q after reduction
   is within 1/(2*q_reduced^2) of A/2^192 and must be a continued fraction
   convergent. Its distance multiplied by q_reduced can only decrease.
   The Euclidean remainders for all such convergents exceed 2^(192-96).
   The omitted prefix bits contribute < 2^-128 after multiplication by
   sig. Thus |x*2/pi - n| > 2^-97, even after the table error, and has
   the same sign as the computed difference. The table retains more
   than 350 relative bits after cancellation. Taking a 256-bit window
   and multiplying by floor(pi/2 * 2^256) costs < 4*2^-256 in radians.
   The reduced angle therefore keeps over 157 relative bits. */
static struct HJFixed fpu_trig_reduce(uint64_t sig, int exponent, unsigned *quadrant,
                                      unsigned *sign)
{
    uint32_t product[FP_REDUCE_WORDS + 4] = {0};
    struct HJFixed fraction = {{0}};
    unsigned point = FP_REDUCE_BITS + 63 - exponent;

    for (unsigned i = 0; i < 2; i++)
    {
        uint32_t digit = (uint32_t)(sig >> (32 * i));
        uint64_t acc = 0;

        for (unsigned j = 0; j < FP_REDUCE_WORDS; j++)
        {
            acc = (acc >> 32) + (uint64_t)digit * fpu_fixed_two_over_pi[j] + product[i + j];
            product[i + j] = (uint32_t)acc;
        }
        product[i + FP_REDUCE_WORDS] = (uint32_t)(acc >> 32);
    }
    for (unsigned i = 0; i < FP_FIXED_FRAC; i++)
        fraction.word[i] = fpu_reduce_word(product, point - (FP_FIXED_FRAC - i) * 32);
    *sign = fraction.word[FP_FIXED_FRAC - 1] >> 31;
    *quadrant = (fpu_reduce_word(product, point) + *sign) & 3;
    if (*sign)
        fraction = fpu_fixed_sub(fpu_fixed_one, fraction);
    return fpu_fixed_mul(fraction, fpu_fixed_pi_half);
}

struct HJTrigSeries
{
    struct HJFixed factor, cosine;
};

static struct HJFixed fpu_trig_term(struct HJFixed term, struct HJFixed square, unsigned divisor)
{
    return fpu_fixed_div_small(fpu_fixed_mul(term, square), divisor);
}

/* Compute sin(a)/a and cos(a), or sinh(a)/a and cosh(a), for an angle
   below 0.786. The input a has error < 4 U, where U = 2^-256, and
   the computed square has error < 8 U.
   The term error obeys E' <= 0.31 E + 9/2 + 1 < 8 when E < 8.
   Summation is exact and the tail after term 36 is below U (bound the
   remaining factorial terms by a geometric series). Both errors are
   < 289 U. Multiplication by a to recover the sine costs < 1024 U total. */
static struct HJTrigSeries fpu_trig_series(struct HJFixed a, int hyperbolic)
{
    struct HJFixed square = fpu_fixed_mul(a, a), s = fpu_fixed_one, c = s;
    struct HJTrigSeries sum = {s, c};

    for (unsigned k = 2; k <= 72; k += 2)
    {
        s = fpu_trig_term(s, square, k * (k + 1));
        c = fpu_trig_term(c, square, (k - 1) * k);
        if (hyperbolic || !(k & 2))
        {
            sum.factor = fpu_fixed_add(sum.factor, s);
            sum.cosine = fpu_fixed_add(sum.cosine, c);
        }
        else
        {
            sum.factor = fpu_fixed_sub(sum.factor, s);
            sum.cosine = fpu_fixed_sub(sum.cosine, c);
        }
    }
    return sum;
}

/* The reduction gives |sin(a)| > 2^-97 by sin(a) >= 2*a/pi, and
   cos(a) > 1/2. For the unreduced path a >= 2^-36. The computed
   exponents are therefore >= -98, in either quadrant ordering.
   Let s be the larger shift, including halving the numerator, and
   E = 1024 U * 2^s with U = 2^-256. The computed denominator before
   shifting is below 2, so its shift is nonnegative and
   1024 U <= E <= 2^-148. The shifted numerator N in [1/2, 1)
   has error <= E + U, allowing for truncation when halving.
   The shifted denominator D in [1, 2) has error <= E.
   Since N/D < 1 and the exact scaled denominator is >= 1 - E,
   the quotient error including division truncation is less than
   (2*E + U)/(1 - E) + U < 4*E = 2^(-244 + s).
   The width is 2^(-243 + s), at most 2^-241 for |a| >= pi/8
   and 2^-145 at the certified shift limit of 98. The truncated
   quotient is >= 1/4, so even the largest radius, 2^-146,
   leaves the lower endpoint above 1/8, well above the 2^-100
   minimum in fpu_fixed_enclosure(). */
static struct HJFloat fpu_trig_tangent(struct HJFixed sine, struct HJFixed cosine,
                                       unsigned sign, const struct HJFloatFormat *fmt,
                                       unsigned mode, unsigned *status,
                                       struct HJFloatIntermediate *intermediate)
{
    int numerator_shift = -fpu_fixed_exponent(sine) - 1;
    int denominator_shift = -fpu_fixed_exponent(cosine);
    int max_shift = numerator_shift > denominator_shift ? numerator_shift : denominator_shift;
    struct HJFixed ratio = fpu_fixed_ratio(fpu_fixed_shift(sine, numerator_shift),
                                           fpu_fixed_shift(cosine, denominator_shift));

    return fpu_trig_center(ratio, -244 + max_shift, denominator_shift - numerator_shift,
                           sign, fmt, mode, status, intermediate);
}

/* Below 1/2, the factorial series bound the cosine/cosh correction
   by x*x and the sine/sinh correction divided by |x| by x*x/4.
   Dividing by cosine/cosh (>= 7/8) bounds |tan(x)/x - 1| and
   |tanh(x)/x - 1| by 2*x*x. The derivatives of atan, asin and
   atanh differ from 1 by < 2*x*x on this interval and have a fixed
   side of 1. The series and derivatives likewise give the signs
   of the other corrections. With |x| < 2^-36 and m < 2 the error
   is < 2^-69 at the indicated scale, even for an extended denormal. */
static struct HJFloat fpu_trig_tiny(struct HJFixed m, int exponent, unsigned operation,
                                    unsigned sign, const struct HJFloatFormat *fmt, unsigned mode,
                                    unsigned *status, struct HJFloatIntermediate *intermediate)
{
    int even = operation == FP_COS || operation == FP_COSH;
    int above = operation != FP_SIN && operation != FP_COS &&
                operation != FP_ATAN && operation != FP_TANH;

    return fpu_fixed_adjacent(even ? fpu_fixed_one : m, -69, above, even ? 0 : exponent,
                              even ? 0 : sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_trig_circular(uint64_t sig, int exponent, unsigned operation,
                                       unsigned sign, struct HJFloat *other,
                                       const struct HJFloatFormat *fmt, unsigned mode,
                                       unsigned *status, struct HJFloatIntermediate *intermediate)
{
    unsigned q = 0, reduced_sign = 0, sin_sign, cos_sign;
    struct HJFixed a, sine, cosine;
    struct HJTrigSeries series;
    struct HJFloatIntermediate cos_intermediate;

    if (exponent < -36)
    {
        struct HJFixed m = fpu_fixed_significand(sig);

        if (operation == FP_SINCOS)
        {
            *other = fpu_trig_tiny(m, exponent, FP_COS, sign, fmt, mode,
                                   status, &cos_intermediate);
            operation = FP_SIN;
        }
        return fpu_trig_tiny(m, exponent, operation, sign, fmt, mode, status, intermediate);
    }
    a = exponent < -1 ? fpu_fixed_shift(fpu_fixed_significand(sig), exponent) :
                       fpu_trig_reduce(sig, exponent, &q, &reduced_sign);
    series = fpu_trig_series(a, 0);
    sine = fpu_fixed_mul(a, series.factor);
    cosine = series.cosine;
    sin_sign = sign ^ (((q >> 1) ^ ((q & 1) ? 0 : reduced_sign)) << 15);
    cos_sign = ((((q + 1) >> 1) ^ ((q & 1) ? reduced_sign : 0)) & 1) << 15;
    if (q & 1)
    {
        struct HJFixed swap = sine;

        sine = cosine;
        cosine = swap;
    }
    if (operation == FP_TAN)
        return fpu_trig_tangent(sine, cosine, sin_sign ^ cos_sign, fmt, mode,
                                status, intermediate);
    if (operation == FP_COS)
        return fpu_fixed_center(cosine, 1024, 0, cos_sign, fmt, mode, status, intermediate);
    if (operation == FP_SINCOS)
        *other = fpu_fixed_center(cosine, 1024, 0, cos_sign, fmt, mode, status, &cos_intermediate);
    return fpu_fixed_center(sine, 1024, 0, sin_sign, fmt, mode, status, intermediate);
}

/* Restoring square root of the fixed-point integer shifted left 256 bits.
   Consume two input bits per iteration. The root is rounded down by < U. */
static struct HJFixed fpu_fixed_sqrt(struct HJFixed x)
{
    struct HJFixed root = {{0}}, rem = {{0}};

    for (int pair = 256; pair >= 0; pair--)
    {
        struct HJFixed trial = fpu_fixed_shift(root, 2);

        trial.word[0] |= 1;
        rem = fpu_fixed_shift(rem, 2);
        if (pair >= 128)
            rem.word[0] |= (x.word[(pair - 128) / 16] >> (2 * (pair % 16))) & 3;
        root = fpu_fixed_shift(root, 1);
        if (fpu_fixed_cmp(rem, trial) >= 0)
        {
            rem = fpu_fixed_sub(rem, trial);
            root.word[0] |= 1;
        }
    }
    return root;
}

/* atan(t) on [0,1] uses atan(t) = pi/4 - atan((1-t)/(1+t)) above 1/2.
   After reduction the square is <= 1/4. The recurrence costs < 3 U
   per power (E' <= E/4 + 2), and division < U per term. The first
   omitted term, <= (1/2)^259/259, is below U. The ratio and pi/4
   each cost < U, so the total error is < 1024 U. */
static struct HJFixed fpu_fixed_atan(struct HJFixed t)
{
    struct HJFixed one = fpu_fixed_one, half = fpu_fixed_shift(one, -1);
    int reflect = fpu_fixed_cmp(t, half) > 0;
    struct HJFixed square, sum, power;

    if (reflect)
        t = fpu_fixed_ratio(fpu_fixed_sub(one, t), fpu_fixed_add(one, t));
    square = fpu_fixed_mul(t, t);
    sum = power = t;
    for (unsigned odd = 3; odd <= 257; odd += 2)
    {
        struct HJFixed term;

        power = fpu_fixed_mul(power, square);
        term = fpu_fixed_div_small(power, odd);
        if (odd & 2)
            sum = fpu_fixed_sub(sum, term);
        else
            sum = fpu_fixed_add(sum, term);
    }
    return reflect ? fpu_fixed_sub(fpu_fixed_shift(fpu_fixed_pi_half, -1), sum) : sum;
}

/* For |x| <= 1/2, asin(|x|) = atan(|x|/sqrt(1-x*x)). The square,
   root and division cost < 8 U together, since the root exceeds 3/4.
   Otherwise use acos(|x|) = 2*atan(sqrt((1-|x|)/(1+|x|))).
   Both 1-|x| and 1+|x| are exact before division. For an extended
   source below one, 1-|x| >= 2^-64, so the exact ratio exceeds
   2^-65. The root amplifies the ratio error by < 2^33, then
   truncates by < U. Since |atan'| <= 1,
   doubling and the pi additions/subtractions leave error < 2^36 U. */
static struct HJFixed fpu_fixed_asin_acos(struct HJFixed x, unsigned operation, unsigned sign)
{
    struct HJFixed one = fpu_fixed_one, angle;

    if (fpu_fixed_cmp(x, fpu_fixed_shift(one, -1)) <= 0)
    {
        struct HJFixed root = fpu_fixed_sqrt(fpu_fixed_sub(one, fpu_fixed_mul(x, x)));

        angle = fpu_fixed_atan(fpu_fixed_ratio(x, root));
        if (operation == FP_ASIN)
            return angle;
        return sign ? fpu_fixed_add(fpu_fixed_pi_half, angle) :
                      fpu_fixed_sub(fpu_fixed_pi_half, angle);
    }
    angle = fpu_fixed_ratio(fpu_fixed_sub(one, x), fpu_fixed_add(one, x));
    angle = fpu_fixed_shift(fpu_fixed_atan(fpu_fixed_sqrt(angle)), 1);
    if (operation == FP_ASIN)
        return fpu_fixed_sub(fpu_fixed_pi_half, angle);
    return sign ? fpu_fixed_sub(fpu_fixed_shift(fpu_fixed_pi_half, 1), angle) : angle;
}

static struct HJFixed fpu_fixed_atanh(struct HJFixed m, int exponent)
{
    int plus = exponent, minus = exponent;
    struct HJFixed up = fpu_fixed_log1p_arg(m, &plus, 0);
    struct HJFixed down = fpu_fixed_log1p_arg(m, &minus, 1);

    /* (ln(1+x) - ln(1-x))/2. Both arguments are exact, even next
       to one. Each log series, including its input division, costs
       < 512 U. The exponent of 1-x has magnitude at most 64, so
       multiplication by the stored ln(2) costs < 64 U. */
    return fpu_fixed_shift(fpu_fixed_add(fpu_fixed_ln(up, plus), fpu_fixed_ln(down, minus)), -1);
}

static struct HJFloat fpu_trig_inverse(struct HJFixed m, int exponent, unsigned operation,
                                       unsigned sign, const struct HJFloatFormat *fmt,
                                       unsigned mode, unsigned *status,
                                       struct HJFloatIntermediate *intermediate)
{
    struct HJFixed angle;
    int error;

    /* For large atan, pi/2 - atan(x) <= 1/x. For very small x,
       |acos(x) - pi/2| <= 2|x|. Include the floor error of pi/2. */
    if ((operation == FP_ATAN && exponent >= 128) || (operation == FP_ACOS && exponent < -128))
        return fpu_trig_center(fpu_fixed_pi_half, -126, 0, operation == FP_ACOS ? 0 : sign,
                               fmt, mode, status, intermediate);
    if (exponent < -36 && operation != FP_ACOS)
        return fpu_trig_tiny(m, exponent, operation, sign, fmt, mode, status, intermediate);
    if (operation == FP_ATANH)
    {
        angle = fpu_fixed_atanh(m, exponent);
        error = -246;
    }
    else if (operation == FP_ATAN)
    {
        /* Above one, atan(x) = pi/2 - atan(1/x). The reciprocal
           contributes < U and |atan'| <= 1. */
        if (exponent >= 0 && (exponent || fpu_fixed_cmp(m, fpu_fixed_one) > 0))
        {
            angle = fpu_fixed_ratio(fpu_fixed_shift(fpu_fixed_one, -exponent), m);
            angle = fpu_fixed_sub(fpu_fixed_pi_half, fpu_fixed_atan(angle));
        }
        else
            angle = fpu_fixed_atan(fpu_fixed_shift(m, exponent));
        error = -245;
    }
    else
    {
        angle = fpu_fixed_asin_acos(fpu_fixed_shift(m, exponent), operation, sign);
        error = -220;
    }
    return fpu_trig_center(angle, error, 0, operation == FP_ACOS ? 0 : sign, fmt, mode,
                           status, intermediate);
}

static struct HJFloat fpu_hyperbolic_small(struct HJFixed m, int exponent, unsigned operation,
                                           unsigned sign, const struct HJFloatFormat *fmt,
                                           unsigned mode, unsigned *status,
                                           struct HJFloatIntermediate *intermediate)
{
    struct HJTrigSeries series = fpu_trig_series(fpu_fixed_shift(m, exponent), 1);

    if (operation == FP_COSH)
        return fpu_fixed_center(series.cosine, 1024, 0, 0, fmt, mode, status, intermediate);
    /* sinh(x)/x < cosh(x). Since cosh(x) >= 1, the ratio costs
       < 2*289 U + U. Multiplying by m < 2 costs < 2048 U in all. */
    if (operation == FP_TANH)
        series.factor = fpu_fixed_ratio(series.factor, series.cosine);
    return fpu_fixed_center(fpu_fixed_mul(m, series.factor), 2048, exponent, sign, fmt, mode,
                            status, intermediate);
}

static struct HJFloat fpu_hyperbolic(struct HJFixed m, int exponent, unsigned operation,
                                     unsigned sign, const struct HJFloatFormat *fmt, unsigned mode,
                                     unsigned *status, struct HJFloatIntermediate *intermediate)
{
    struct HJFixed y, plus, minus;
    int scale;

    if (operation == FP_COSH)
        sign = 0;
    if (exponent < -36)
        return fpu_trig_tiny(m, exponent, operation, sign, fmt, mode, status, intermediate);
    if (exponent < -1)
        return fpu_hyperbolic_small(m, exponent, operation, sign, fmt, mode, status, intermediate);
    /* For x >= 32, 1-tanh(x) < 2*e^(-2x) < 2^-90 since ln(2) < 7/10. */
    if (operation == FP_TANH && exponent >= 5)
        return fpu_fixed_adjacent(fpu_fixed_one, -90, 0, 0, sign, fmt, mode, status, intermediate);
    /* At |x| >= 2^14, even sinh(|x|) exceeds the extended range. */
    if (exponent >= 14)
        return fpu_round_finite(FP_INTEGER_BIT, 1, fmt->max_exp + 1, sign, fmt, mode,
                                status, intermediate);

    /* Let n be the integer part of the computed y, which approximates
       x*log2(e). The terms approximate exp(x)*2^-n and exp(-x)*2^-n.
       As in fpu_exp_reduced, each exp costs < 65536 U before shifting.
       Sum/difference costs < 2^18 U. For tanh, the sum is >= 1,
       and the numerator is smaller, so division costs < 2^20 U
       including both input errors. */
    y = fpu_fixed_mul(fpu_fixed_shift(m, exponent), fpu_fixed_log2e);
    scale = (int)y.word[FP_FIXED_FRAC];
    y.word[FP_FIXED_FRAC] = 0;
    plus = fpu_fixed_exp_fraction(y);
    minus = fpu_fixed_exp_fraction(fpu_fixed_sub(fpu_fixed_one, y));
    minus = fpu_fixed_shift(minus, -2 * scale - 1);
    if (operation == FP_TANH)
    {
        y = fpu_fixed_ratio(fpu_fixed_sub(plus, minus), fpu_fixed_add(plus, minus));
        return fpu_trig_center(y, -236, 0, sign, fmt, mode, status, intermediate);
    }
    y = operation == FP_COSH ? fpu_fixed_add(plus, minus) : fpu_fixed_sub(plus, minus);
    return fpu_trig_center(y, -238, scale - 1, sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_trig_special(struct HJFloat src, unsigned operation,
                                       const struct HJFloatFormat *fmt, unsigned mode,
                                       unsigned *status, struct HJFloatIntermediate *intermediate)
{
    unsigned sign = src.se & 0x8000;
    struct HJFloat one = {FP_INTEGER_BIT, FP_BIAS};

    if (fpu_is_nan(src))
        return fpu_quiet(src, status);
    if (!fpu_special(src))
    {
        if (operation == FP_COS || operation == FP_COSH)
            return one;
        if (operation != FP_ACOS)
            return (struct HJFloat){0, (uint16_t)sign};
        sign = 0;
    }
    else if (operation == FP_TANH)
    {
        one.se |= sign;
        return one;
    }
    else if (operation == FP_SINH || operation == FP_COSH)
        return (struct HJFloat){0, (uint16_t)(0x7FFF | (operation == FP_SINH ? sign : 0))};
    else if (operation != FP_ATAN)
        return fpu_invalid(status);
    return fpu_fixed_center(fpu_fixed_pi_half, 1, 0, sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_trig_unit(unsigned operation, int exponent, uint64_t sig,
                                    unsigned sign, const struct HJFloatFormat *fmt, unsigned mode,
                                    unsigned *status, struct HJFloatIntermediate *intermediate)
{
    if (exponent > 0 || sig > FP_INTEGER_BIT)
        return fpu_invalid(status);
    if (operation == FP_ATANH)
    {
        *status |= FP_DZ;
        return (struct HJFloat){0, (uint16_t)(sign | 0x7FFF)};
    }
    if (operation == FP_ASIN)
        return fpu_fixed_center(fpu_fixed_pi_half, 1, 0, sign, fmt, mode, status, intermediate);
    if (sign)
        return fpu_fixed_center(fpu_fixed_shift(fpu_fixed_pi_half, 1), 2, 0, 0, fmt, mode,
                                status, intermediate);
    return (struct HJFloat){0};
}

static struct HJFloat fpu_trigonometric(struct HJFloat src, unsigned operation,
                                       struct HJFloat *other, const struct HJFloatFormat *fmt,
                                       unsigned mode, unsigned *status,
                                       struct HJFloatIntermediate *intermediate)
{
    unsigned sign = src.se & 0x8000;
    int exponent;
    struct HJFixed m;

    if (fpu_special(src) || !src.sig)
    {
        if (operation == FP_SINCOS)
        {
            *other = fpu_trig_special(src, FP_COS, fmt, mode, status, intermediate);
            operation = FP_SIN;
        }
        return fpu_trig_special(src, operation, fmt, mode, status, intermediate);
    }
    exponent = fpu_magnitude_exp(&src);
    if ((operation == FP_ASIN || operation == FP_ACOS || operation == FP_ATANH) && exponent >= 0)
        return fpu_trig_unit(operation, exponent, src.sig, sign, fmt, mode, status, intermediate);
    if (operation == FP_SIN || operation == FP_COS || operation == FP_TAN || operation == FP_SINCOS)
        return fpu_trig_circular(src.sig, exponent, operation, sign, other, fmt, mode,
                                 status, intermediate);
    m = fpu_fixed_significand(src.sig);
    if (operation == FP_SINH || operation == FP_COSH || operation == FP_TANH)
        return fpu_hyperbolic(m, exponent, operation, sign, fmt, mode, status, intermediate);
    return fpu_trig_inverse(m, exponent, operation, sign, fmt, mode, status, intermediate);
}

/* Additional possible exceptions beyond SNAN, before reading an EA.
   The reduction bound puts |cos| above 2^-97 and |tan| below 2^97,
   within even single's range. The smallest nonzero acos result is
   above 2^-32 since an extended x below one has 1-x >= 2^-64 and
   1-cos(a) <= a*a/2. */
static unsigned fpu_trig_exceptions(unsigned operation)
{
    switch (operation)
    {
    case FP_SIN: case FP_SINCOS: case FP_TAN: case FP_ASIN:
        return FP_OPERR | FP_UNFL | FP_INEX2;
    case FP_ACOS: case FP_COS:
        return FP_OPERR | FP_INEX2;
    case FP_ATANH:
        return FP_OPERR | FP_DZ | FP_UNFL | FP_INEX2;
    case FP_ATAN: case FP_TANH:
        return FP_UNFL | FP_INEX2;
    case FP_SINH:
        return FP_OVFL | FP_UNFL | FP_INEX2;
    case FP_COSH:
        return FP_OVFL | FP_INEX2;
    default:
        return 0;
    }
}

/* Additional possible exceptions beyond SNAN, before reading an EA. */
static unsigned fpu_trans_exceptions(unsigned operation)
{
    switch (operation)
    {
    case FP_LOGN: case FP_LOG10:
        return FP_OPERR | FP_DZ | FP_INEX2;
    case FP_LOGNP1:
        return FP_OPERR | FP_DZ | FP_INEX2 | FP_UNFL;
    case FP_ETOX: case FP_ETOXM1: case FP_TENTOX:
        return FP_OVFL | FP_UNFL | FP_INEX2;
    default:
        return 0;
    }
}

static struct HJFloat fpu_round_integer(struct HJFloat value, unsigned mode, unsigned *status)
{
    unsigned sign = value.se & 0x8000;
    int exponent;

    if (fpu_special(value))
        return fpu_quiet(value, status);
    if (!value.sig)
        return (struct HJFloat){0, (uint16_t)sign};
    exponent = fpu_magnitude_exp(&value);
    if (exponent < 63)
    {
        value.sig = fpu_round_sig(value.sig, 0, 63 - exponent, mode, sign != 0, status);
        if (!value.sig)
            return (struct HJFloat){0, (uint16_t)sign};
        exponent = fpu_normalize(&value.sig, 63);
    }
    value.se = (uint16_t)(sign | (unsigned)(exponent + FP_BIAS));
    return value;
}

static int fpu_muldiv_exp(struct HJFloat *value, const struct HJFloatFormat *fmt)
{
    int exponent = fpu_magnitude_exp(value);

    /* FSGLMUL and FSGLDIV discard low input bits before the operation.
       Only rounding the resulting product or quotient can set INEX2. */
    if (fmt == &fpu_sgl_format)
        value->sig &= UINT64_MAX << (63 - fmt->fraction);
    return exponent;
}

static int fpu_magnitude_cmp(int a_exp, uint64_t a, int b_exp, uint64_t b)
{
    if (a_exp != b_exp)
        return a_exp < b_exp ? -1 : 1;
    return (a > b) - (a < b);
}

static uint32_t fpu_cc(struct HJFloat value)
{
    uint32_t cc = (value.se & 0x8000) ? FP_N : 0;

    if (fpu_special(value))
        cc |= fpu_is_nan(value) ? FP_NAN : FP_I;
    else if (!value.sig)
        cc |= FP_Z;
    return cc;
}

static uint32_t fpu_compare(struct HJFloat dst, struct HJFloat src, unsigned *status)
{
    int dst_exp, src_exp, order;

    if (fpu_is_nan(dst) || fpu_is_nan(src))
        return fpu_cc(fpu_dyadic_nan(dst, src, status));
    if (!fpu_special(dst) && !fpu_special(src) && !dst.sig && !src.sig)
        return FP_Z;
    if ((dst.se ^ src.se) & 0x8000)
        return (dst.se & 0x8000) ? FP_N : 0;
    dst_exp = fpu_magnitude_exp(&dst);
    src_exp = fpu_magnitude_exp(&src);
    order = fpu_magnitude_cmp(dst_exp, dst.sig, src_exp, src.sig);
    if (dst.se & 0x8000)
        order = -order;
    return order == 0 ? FP_Z : order < 0 ? FP_N : 0;
}

/* Use three low bits below the extended significand and jam any remaining
   alignment bits into the lowest one. A gap that discards bits can cause
   at most one left shift after subtraction. Greater cancellation occurs
   only when the alignment is exact. */
static __uint128_t fpu_align(uint64_t sig, unsigned gap)
{
    __uint128_t wide = (__uint128_t)sig << 3;

    if (gap >= 67)
        return sig != 0;
    return (wide >> gap) | ((wide & (((__uint128_t)1 << gap) - 1)) != 0);
}

static struct HJFloat fpu_add(struct HJFloat dst, struct HJFloat src, int subtract,
                              const struct HJFloatFormat *fmt, unsigned mode, unsigned *status,
                              struct HJFloatIntermediate *intermediate)
{
    int dst_exp, src_exp, order;
    unsigned sign;
    int same_sign;
    __uint128_t high, low, sum;

    if (fpu_is_nan(dst) || fpu_is_nan(src))
        return fpu_dyadic_nan(dst, src, status);
    if (subtract)
        src.se ^= 0x8000;
    same_sign = !((dst.se ^ src.se) & 0x8000);
    if (fpu_special(dst) && fpu_special(src) && !same_sign)
        return fpu_invalid(status);
    if (fpu_special(dst) || fpu_special(src))
        return fpu_special(dst) ? dst : src;
    if (!dst.sig && !src.sig)
        return (struct HJFloat){0, (uint16_t)(same_sign ? dst.se & 0x8000 : (mode == FP_DOWN) << 15)};

    dst_exp = fpu_magnitude_exp(&dst);
    src_exp = fpu_magnitude_exp(&src);
    order = fpu_magnitude_cmp(dst_exp, dst.sig, src_exp, src.sig);
    if (!same_sign && !order)
        return (struct HJFloat){0, (uint16_t)((mode == FP_DOWN) << 15)};
    if (order < 0)
    {
        high = (__uint128_t)src.sig << 3;
        low = fpu_align(dst.sig, src_exp - dst_exp);
        dst_exp = src_exp;
        sign = src.se & 0x8000;
    }
    else
    {
        high = (__uint128_t)dst.sig << 3;
        low = fpu_align(src.sig, dst_exp - src_exp);
        sign = dst.se & 0x8000;
    }
    sum = same_sign ? high + low : high - low;
    if (sum >> 67)
    {
        sum = (sum >> 1) | (sum & 1);
        dst_exp++;
    }
    while (!(sum >> 66))
    {
        sum <<= 1;
        dst_exp--;
    }
    return fpu_round_finite((uint64_t)(sum >> 3), (unsigned)(sum & 7), dst_exp,
                            sign, fmt, mode, status, intermediate);
}

static struct HJFloat fpu_mul(struct HJFloat dst, struct HJFloat src,
                              const struct HJFloatFormat *fmt, unsigned mode, unsigned *status,
                              struct HJFloatIntermediate *intermediate)
{
    unsigned sign = (dst.se ^ src.se) & 0x8000;
    int dst_inf = fpu_special(dst), src_inf = fpu_special(src);
    int dst_exp, src_exp, exponent;
    __uint128_t product;
    uint64_t low;
    unsigned tail;

    if (fpu_is_nan(dst) || fpu_is_nan(src))
        return fpu_dyadic_nan(dst, src, status);
    if (dst_inf || src_inf)
    {
        if ((!dst_inf && !dst.sig) || (!src_inf && !src.sig))
            return fpu_invalid(status);
        return (struct HJFloat){dst_inf ? dst.sig : src.sig, (uint16_t)(sign | 0x7FFF)};
    }
    if (!dst.sig || !src.sig)
        return (struct HJFloat){0, (uint16_t)sign};

    dst_exp = fpu_muldiv_exp(&dst, fmt);
    src_exp = fpu_muldiv_exp(&src, fmt);
    exponent = dst_exp + src_exp;
    /* A 64-by-64 product has its leading bit in position 126 or 127. */
    product = (__uint128_t)dst.sig * src.sig;
    if (product >> 127)
        exponent++;
    else
        product <<= 1;
    low = (uint64_t)product;
    tail = (unsigned)(low >> 63) << 2 | ((low & ~FP_INTEGER_BIT) != 0);
    return fpu_round_finite((uint64_t)(product >> 64), tail, exponent, sign, fmt, mode,
                            status, intermediate);
}

static struct HJFloat fpu_div(struct HJFloat dst, struct HJFloat src,
                              const struct HJFloatFormat *fmt, unsigned mode, unsigned *status,
                              struct HJFloatIntermediate *intermediate)
{
    unsigned sign = (dst.se ^ src.se) & 0x8000;
    int dst_inf = fpu_special(dst), src_inf = fpu_special(src);
    int dst_exp, src_exp, exponent;
    __uint128_t quotient = 0, rem;
    unsigned tail;

    if (fpu_is_nan(dst) || fpu_is_nan(src))
        return fpu_dyadic_nan(dst, src, status);
    if (dst_inf && src_inf)
        return fpu_invalid(status);
    if (dst_inf)
        return (struct HJFloat){dst.sig, (uint16_t)(sign | 0x7FFF)};
    if (src_inf)
        return (struct HJFloat){0, (uint16_t)sign};
    if (!src.sig)
    {
        if (!dst.sig)
            return fpu_invalid(status);
        *status |= FP_DZ;
        return (struct HJFloat){0, (uint16_t)(sign | 0x7FFF)};
    }
    if (!dst.sig)
        return (struct HJFloat){0, (uint16_t)sign};

    dst_exp = fpu_muldiv_exp(&dst, fmt);
    src_exp = fpu_muldiv_exp(&src, fmt);
    exponent = dst_exp - src_exp;
    rem = dst.sig;
    if (dst.sig < src.sig)
    {
        rem <<= 1;
        exponent--;
    }
    /* The ratio is now in [1, 2). Generate its 64 significand bits
       and the guard bit. Any remaining quotient bits contribute sticky. */
    for (unsigned i = 0; i < 65; i++)
    {
        quotient <<= 1;
        if (rem >= src.sig)
        {
            rem -= src.sig;
            quotient |= 1;
        }
        rem <<= 1;
    }
    tail = (unsigned)(quotient & 1) << 2 | (rem != 0);
    return fpu_round_finite((uint64_t)(quotient >> 1), tail, exponent, sign, fmt, mode,
                            status, intermediate);
}

static struct HJFloat fpu_extract(struct HJFloat src, int mantissa, unsigned *status)
{
    int exponent;

    if (fpu_special(src))
        return fpu_is_nan(src) ? fpu_quiet(src, status) : fpu_invalid(status);
    if (!src.sig)
        return (struct HJFloat){0, (uint16_t)(src.se & 0x8000)};

    exponent = fpu_magnitude_exp(&src);
    if (mantissa)
        return (struct HJFloat){src.sig, (uint16_t)((src.se & 0x8000) | FP_BIAS)};
    return fpu_decode_scalar(FP_LONG, (uint32_t)exponent, 4);
}

/* Normalize single- and double-precision denormals for register writeback.
   Store infinity with its sign and a zero significand. */
static struct HJFloat fpu_service_image(struct HJFloat value, const struct HJFloatFormat *fmt)
{
    unsigned exponent = value.se & 0x7FFF;

    if (exponent == 0x7FFF)
    {
        if (!(value.sig << 1))
            value.sig = 0;
        return value;
    }
    if (fmt->fraction == 63 || !value.sig)
        return value;
    while (exponent && !(value.sig & FP_INTEGER_BIT))
    {
        value.sig <<= 1;
        exponent--;
    }
    value.se = (uint16_t)((value.se & 0x8000) | exponent);
    return value;
}

static struct HJFloat fpu_scale(struct HJFloat dst, struct HJFloat src,
                                const struct HJFloatFormat *fmt, unsigned mode, unsigned *status,
                                struct HJFloatIntermediate *intermediate)
{
    int src_exp, exponent;

    if (fpu_is_nan(dst) || fpu_is_nan(src))
        return fpu_dyadic_nan(dst, src, status);
    if (fpu_special(src))
        return fpu_invalid(status);
    if (fpu_special(dst) || !dst.sig || !src.sig)
        return fpu_service_image(fpu_round_float(dst, fmt, mode, status, intermediate), fmt);

    src_exp = fpu_magnitude_exp(&src);
    exponent = fpu_magnitude_exp(&dst);
    if (src_exp >= 14)
    {
        /* Large scale factors force a range exception for a finite nonzero
           destination. For underflow use an exponent below half a quantum. */
        exponent = (src.se & 0x8000) ? fmt->min_exp - (int)fmt->fraction - 2
                                     : fmt->max_exp + 1;
    }
    else if (src_exp >= 0)
    {
        int scale = (int)(src.sig >> (63 - src_exp));

        exponent += (src.se & 0x8000) ? -scale : scale;
    }
    return fpu_service_image(fpu_round_finite(dst.sig, 0, exponent, dst.se & 0x8000, fmt, mode,
                                              status, intermediate), fmt);
}

static struct HJFloat fpu_remainder(struct HJFloat dst, struct HJFloat src, int nearest,
                                    const struct HJFloatFormat *fmt, unsigned mode,
                                    unsigned *status, struct HJFloatIntermediate *intermediate,
                                    int *quotient)
{
    unsigned sign = dst.se & 0x8000;
    unsigned q = 0;
    int exponent, gap;
    __uint128_t rem;

    *quotient = 0;
    if (fpu_is_nan(dst) || fpu_is_nan(src))
        return fpu_dyadic_nan(dst, src, status);
    if (fpu_special(dst) || (!fpu_special(src) && !src.sig))
        return fpu_invalid(status);

    *quotient = (dst.se ^ src.se) >> 8 & 0x80;
    if (fpu_special(src) || !dst.sig)
        return fpu_service_image(fpu_round_float(dst, fmt, mode, status, intermediate), fmt);

    exponent = fpu_magnitude_exp(&dst);
    gap = exponent - fpu_magnitude_exp(&src);
    rem = dst.sig;
    if (gap >= 0)
    {
        /* Divide in units of the divisor's least significant bit. Each
           step produces one quotient bit and keeps at most a 65-bit remainder. */
        exponent -= gap;
        for (int bit = gap; bit >= 0; bit--)
        {
            q = (q << 1) & 0x7F;
            if (rem >= src.sig)
            {
                rem -= src.sig;
                q |= 1;
            }
            if (!rem)
            {
                q = bit < 7 ? (q << bit) & 0x7F : 0;
                break;
            }
            if (bit)
                rem <<= 1;
        }
        if (nearest && (2 * rem > src.sig || (2 * rem == src.sig && (q & 1))))
        {
            q = (q + 1) & 0x7F;
            rem = src.sig - rem;
            sign ^= 0x8000;
        }
    }
    else if (nearest && gap == -1 && dst.sig > src.sig)
    {
        /* With a one-bit gap the ratio can be above one half. At the
           exact tie the even quotient is zero. */
        q = 1;
        rem = 2 * (__uint128_t)src.sig - rem;
        sign ^= 0x8000;
    }
    *quotient |= q;
    if (!rem)
        return (struct HJFloat){0, (uint16_t)sign};
    dst.sig = (uint64_t)rem;
    exponent = fpu_normalize(&dst.sig, exponent);
    return fpu_service_image(fpu_round_finite(dst.sig, 0, exponent, sign, fmt, mode, status,
                                              intermediate), fmt);
}

static struct HJFloat fpu_sqrt(struct HJFloat src, const struct HJFloatFormat *fmt,
                               unsigned mode, unsigned *status,
                               struct HJFloatIntermediate *intermediate)
{
    int exponent;
    __uint128_t radicand, root = 0, rem = 0;
    unsigned tail;

    if (fpu_is_nan(src))
        return fpu_quiet(src, status);
    if (!fpu_special(src) && !src.sig)
        return (struct HJFloat){0, (uint16_t)(src.se & 0x8000)};
    if (src.se & 0x8000)
        return fpu_invalid(status);
    if (fpu_special(src))
        return src;

    exponent = fpu_magnitude_exp(&src);
    radicand = (__uint128_t)src.sig << 63;
    if (exponent % 2)
    {
        radicand <<= 1;
        exponent--;
    }
    /* Consume one pair of radicand bits per root bit. The last pair
       is zero: it extends the integer root by one guard bit. The
       trial subtracts (2 * root + 1) after doubling the partial root. */
    for (unsigned i = 0; i < 65; i++)
    {
        __uint128_t trial = (root << 2) | 1;

        rem = (rem << 2) | (radicand >> 126);
        radicand <<= 2;
        root <<= 1;
        if (rem >= trial)
        {
            rem -= trial;
            root |= 1;
        }
    }
    tail = (unsigned)(root & 1) << 2 | (rem != 0);
    return fpu_round_finite((uint64_t)(root >> 1), tail, exponent / 2, 0, fmt, mode,
                            status, intermediate);
}

static uint64_t fpu_binary_bits(struct HJFloat value, const struct HJFloatFormat *fmt)
{
    unsigned frac = fmt->fraction;
    unsigned sign_pos = frac == 23 ? 31 : 63;
    unsigned exp = value.se & 0x7FFF;
    uint64_t payload = (value.sig & ~FP_INTEGER_BIT) >> (63 - frac);

    if (exp == 0x7FFF)
        exp = 2 * fmt->max_exp + 1;
    else if (value.sig & FP_INTEGER_BIT)
        exp = (unsigned)((int)exp - FP_BIAS + fmt->max_exp);
    else
        exp = 0;
    return (uint64_t)(value.se >> 15) << sign_pos | (uint64_t)exp << frac | payload;
}

static uint64_t fpu_integer_bits(struct HJFloat value, unsigned size, unsigned mode,
                                 unsigned *status)
{
    unsigned width = size * 8;
    uint64_t bound = UINT64_C(1) << (width - 1);
    int negative = (value.se & 0x8000) != 0;
    int exponent = (value.se & 0x7FFF) - FP_BIAS;
    uint64_t magnitude;

    if (exponent == FP_BIAS + 1 && (value.sig & ~FP_INTEGER_BIT))
    {
        value = fpu_quiet(value, status);
        if (!(*status & FP_SNAN))
            *status |= FP_OPERR;
        return value.sig >> (64 - width);
    }
    if (!value.sig && exponent != FP_BIAS + 1)
        return 0;
    if (exponent != FP_BIAS + 1)
    {
        exponent = fpu_normalize(&value.sig, exponent);
        if (exponent < (int)width)
        {
            magnitude = fpu_round_sig(value.sig, 0, 63 - exponent, mode, negative, status);
            if (magnitude <= bound - !negative)
                return negative ? (bound * 2 - magnitude) & (bound * 2 - 1) : magnitude;
        }
    }
    /* Invalid integer conversions saturate and suppress current INEX2. */
    *status = FP_OPERR;
    return bound - !negative;
}

static uint64_t fpu_bits(const uint16_t *words, unsigned size)
{
    uint64_t value = words[0];

    for (unsigned i = 1; i < size / 2; i++)
        value = value << 16 | words[i];
    return size == 1 ? value & 0xFF : value;
}

static void fpu_words(uint16_t *words, unsigned size, uint64_t bits)
{
    unsigned count = size == 1 ? 1 : size / 2;

    for (unsigned i = count; i > 0; i--)
    {
        words[i - 1] = (uint16_t)bits;
        bits >>= 16;
    }
}

static uint32_t fpu_address(struct HJCpu *c, const struct M68KEngFPUStep *step,
                            const struct HJEA *ea, const struct HJIndirect *indirect,
                            unsigned stride, int *blocked)
{
    uint32_t base, index = 0;

    switch (ea->mode)
    {
    case EA_ABS:
    case EA_PCDISP: return ea->value;
    case EA_PRE: return step->a[ea->reg] - stride;
    case EA_IND:
    case EA_POST: return step->a[ea->reg];
    default: break;
    }
    base = ea->mode == EA_PCIDX ? ea->value :
        (ea->base_suppressed ? 0 : step->a[ea->reg]) + (uint32_t)ea->disp;
    if ((ea->mode == EA_IDX || ea->mode == EA_PCIDX) && !ea->index_suppressed)
    {
        index = ea->xreg < 8 ? step->d[ea->xreg] : step->a[ea->xreg - 8];
        if (!ea->xlong)
            index = (uint32_t)(int32_t)(int16_t)index;
        index <<= ea->scale;
    }
    if (!indirect->iis)
        return base + index;
    if (indirect->iis < 4)
    {
        base += index;
        index = 0;
    }
    if (blocked && !mj_direct(c->owner->domain, base, 4, M68KENG_RANGE_READ_HOST))
    {
        *blocked = 1;
        return 0;
    }
    return slow_access(c->st, base, 0, SLOW_R32, step->pc) + index + indirect->outer;
}

static void fpu_transfer_memory(struct HJCpu *c, uint32_t pc, uint32_t addr, unsigned size,
                                 uint16_t *words, int out, int push_controls)
{
    unsigned count = size / 2;

    if (size == 1)
    {
        if (out)
            mj_write(c, addr, 1, words[0] & 0xFF, pc);
        else
            words[0] = (uint16_t)mj_read(c, addr, 1, pc);
    }
    else if (out && push_controls)
    {
        /* Each predecrement pushes a longword. The final image
           has FPCR, FPSR and FPIAR in ascending addresses. */
        for (unsigned i = count; i > 0; i -= 2)
        {
            mj_write(c, addr + 2 * (i - 2), 2, words[i - 2], pc);
            mj_write(c, addr + 2 * (i - 1), 2, words[i - 1], pc);
        }
    }
    else
    {
        for (unsigned i = 0; i < count; i++)
        {
            if (out)
                mj_write(c, addr + 2 * i, 2, words[i], pc);
            else
                words[i] = (uint16_t)mj_read(c, addr + 2 * i, 2, pc);
        }
    }
}

static LONG fpu_movem_step(struct M68KEngCPU *owner, struct M68KEngFPUStep *step)
{
    struct M68KEngFPUState *fpu = &owner->fpu;
    struct HJCpu *c = owner->tr;
    struct HJDec d = { .dom = owner->domain, .at = step->pc + 4 };
    struct HJEA ea;
    struct HJIndirect indirect = {0};
    unsigned extension = step->extension, reg = step->opcode & 7;
    unsigned mode = (step->opcode >> 3) & 7, mask = extension & 0xFFu, allowed;
    int out = (extension >> 13) == FP_MOVEM_STORE;
    int pre = !(extension & 0x1000u);
    uint32_t addr;

    if ((extension & 0x0700u) || (pre && !out))
        return M68KENG_ERR_UNSUPPORTED;
    if (extension & 0x0800u)
    {
        if (extension & 0x008Fu)
            return M68KENG_ERR_UNSUPPORTED;
        mask = step->d[(extension >> 4) & 7] & 0xFFu;
    }
    /* Predecrement is a store form. The other format uses control
       alterable EAs, plus postincrement for a load. */
    allowed = pre ? M(EA_PRE) : out ? M_CALT : M_CALT | M(EA_POST);
    if (!decode_ea_full(&d, mode, reg, 12, allowed, &ea, &indirect) || d.bad)
        return M68KENG_ERR_UNSUPPORTED;
    if (!mask)
    {
        step->next_pc = d.at;
        return M68KENG_OK;
    }

    c->st->abort = 0;
    addr = fpu_address(c, step, &ea, &indirect, 0, NULL);
    if (c->st->abort)
        return M68KENG_ERR_STATE;
    for (unsigned i = 0; i < 8; i++)
    {
        unsigned fp = pre ? 7 - i : i;
        uint16_t words[6] = {0};

        /* In both formats bit 7 selects the first register transferred.
           Each register has an exponent word, padding and a significand. */
        if (!(mask & (0x80u >> i)))
            continue;
        if (pre)
            addr -= 12;
        if (out)
        {
            words[0] = fpu->fp_sign_exp[fp];
            fpu_words(words + 2, 8, fpu->fp_significand[fp]);
        }
        fpu_transfer_memory(c, step->pc, addr, 12, words, out, 0);
        if (c->st->abort)
            return M68KENG_ERR_STATE;
        if (!out)
        {
            fpu->fp_sign_exp[fp] = words[0];
            fpu->fp_significand[fp] = fpu_bits(words + 2, 8);
        }
        if (!pre)
            addr += 12;
    }
    /* A terminal host stop keeps completed transfers. The FPU step
       commits its integer writeback only after the whole instruction. */
    if (pre || ea.mode == EA_POST)
        step->a[reg] = addr;
    step->next_pc = d.at;
    return M68KENG_OK;
}

static LONG fpu_frame_step(struct M68KEngCPU *owner, struct M68KEngFPUStep *step, int prefetched)
{
    struct M68KEngFPUState *fpu = &owner->fpu;
    struct HJCpu *c = owner->tr;
    struct HJDec d =
    {
        .dom = owner->domain, .at = step->pc + 2,
        .prefetched = prefetched ? &step->extension : NULL
    };
    struct HJEA ea;
    struct HJIndirect indirect = {0};
    unsigned reg = step->opcode & 7, mode = (step->opcode >> 3) & 7;
    int restore = (step->opcode & 0x0040u) != 0, blocked = 0;
    unsigned allowed = restore ? M_CTRL | M(EA_POST) : M_CALT | M(EA_PRE);
    unsigned size = owner->fpu_frame_size ? owner->fpu_frame_size : 4;
    uint32_t addr;

    if (!(step->sr & 0x2000u) ||
        !decode_ea_full(&d, mode, reg, size, allowed, &ea, &indirect) || d.bad)
        return M68KENG_ERR_UNSUPPORTED;
    c->st->abort = 0;
    addr = fpu_address(c, step, &ea, &indirect, size, restore ? &blocked : NULL);
    if (c->st->abort)
        return M68KENG_ERR_STATE;
    if (restore)
    {
        uint16_t words[MJ_FPU_BUSY_FRAME / 2], header;

        /* Reject an unrecognized header before an access through the bus. */
        if (blocked || !mj_direct(owner->domain, addr, 2, M68KENG_RANGE_READ_HOST))
            return M68KENG_ERR_UNSUPPORTED;
        header = (uint16_t)mj_read(c, addr, 2, step->pc);
        /* Version zero is the null frame. Version $41, or $40, with a
           zero size byte is the idle frame: one long word in all. */
        if (!(header & 0xFF00u) || header == 0x4100u || header == 0x4000u)
            size = 4;
        else if (header == 0x4130u)
            size = MJ_FPU_SHORT_FRAME;
        else if (header == 0x4160u)
            size = MJ_FPU_BUSY_FRAME;
        else
            return M68KENG_ERR_UNSUPPORTED;
        words[0] = header;
        fpu_transfer_memory(c, step->pc, addr + 2, size - 2, words + 1, 0, 0);
        if (c->st->abort)
            return M68KENG_ERR_STATE;
        if (!(header & 0xFF00u))
        {
            /* Null: back to the reset state. */
            mj_fpu_reset(fpu);
            owner->fpu_frame_size = 0;
            owner->fpu_live = 0;
        }
        else if (size == 4)
        {
            /* Idle: no internal state, the registers stay as they are. */
            owner->fpu_frame_size = 0;
            owner->fpu_live = 1;
        }
        else
        {
            memcpy(owner->fpu_frame, words, size);
            owner->fpu_frame_size = size;
            owner->fpu_live = 1;
        }
    }
    else
    {
        /* A pending exception frame, else idle once any FP instruction
           has run, else null for an FPU still in its reset state. */
        if (owner->fpu_frame_size)
            fpu_transfer_memory(c, step->pc, addr, size, owner->fpu_frame, 1, 0);
        else
            slow_access(c->st, addr, owner->fpu_live ? 0x41000000u : 0, SLOW_W32, step->pc);
        if (c->st->abort)
            return M68KENG_ERR_STATE;
        owner->fpu_frame_size = 0;
    }
    if (ea.mode == EA_PRE)
        step->a[reg] = addr;
    else if (ea.mode == EA_POST)
        step->a[reg] = addr + size;
    /* Neither takes a held exception. FSAVE saves its frame and clears
       it; FRESTORE never brings one back. */
    owner->fpu_pending = 0;
    step->next_pc = d.at;
    return M68KENG_OK;
}

static void fpu_update_status(struct M68KEngFPUState *fpu, uint32_t cc,
                              int out, unsigned status, uint32_t pc)
{
    unsigned accrued = 0;

    if (status & (FP_BSUN | FP_SNAN | FP_OPERR))
        accrued |= 0x80;
    if (status & FP_OVFL)
        accrued |= 0x40;
    if (status & FP_DZ)
        accrued |= 0x10;
    if ((status & (FP_UNFL | FP_INEX2)) == (FP_UNFL | FP_INEX2))
        accrued |= 0x20;
    if (status & (FP_OVFL | FP_INEX2 | FP_INEX1))
        accrued |= 0x08;
    fpu->fpsr = (fpu->fpsr & ~0x0000FF00u) | status | accrued;
    if (!out)
        fpu->fpsr = (fpu->fpsr & ~0x0F000000u) | cc;
    fpu->fpiar = pc;
}

/* The signaling predicates have the same truth values as the IEEE-aware
   predicates. Index each truth mask by N:Z:NAN, omitting I. Use all three
   bits independently because software can write FPSR directly. */
static int fpu_condition(unsigned predicate, uint32_t fpsr)
{
    static const uint8_t truth[] =
    {
        0x00, 0xCC, 0x01, 0xCD, 0x10, 0xDC, 0x11, 0x55, /* F through OR */
        0xAA, 0xEE, 0xAB, 0xEF, 0xBA, 0xFE, 0x33, 0xFF  /* UN through T */
    };
    unsigned cc = ((fpsr >> 25) & 6) | ((fpsr >> 24) & 1);

    return (truth[predicate & 15] >> cc) & 1;
}

/* run() passes a trap; the step of the interface passes one marked
   prefetched. A step has an exception result only with ABI 1.2 delivery
   (deliver), and only for vectors 49 to 54; otherwise it declines before
   effects. */
enum { MJ_FPU_EXCEPTION = -1, MJ_FPU_FPSP = -2 };

struct MJFPUTrap
{
    uint32_t stacked_pc;
    unsigned vector;
    unsigned format;    /* of the 68040 frame: 0, 2 or 3 */
    uint32_t ea;        /* format 3: the address written, 0 for Dn */
    int completed;
    int arithmetic;     /* host tests: enabled vectors 49 to 54 reported at once */
    int deliver;        /* M68KENG_CAP_FPU_EXC: move outs reported after the
                           store, register destinations held */
    int prefetched;     /* the step of the interface, not run() */
};

static int fpu_run_route(const struct MJFPUTrap *trap)
{
    return trap && !trap->prefetched;
}

static unsigned fpu_enabled_exception(unsigned status, ULONG fpcr)
{
    /* The enable byte is ordered from highest to lowest priority. */
    unsigned enabled = status & fpcr & 0xFF00u;

    for (unsigned bit = FP_BSUN; bit >= FP_INEX1; bit >>= 1)
        if (enabled & bit)
            return bit;
    return 0;
}

static LONG fpu_raise(struct M68KEngCPU *owner, const struct M68KEngFPUStep *step,
                      struct MJFPUTrap *trap, unsigned exception, uint32_t next,
                      int completed, struct HJFloat src, struct HJFloat dst,
                      const struct HJFloatIntermediate *intermediate)
{
    static const unsigned vectors[] = {48, 54, 52, 53, 51, 50, 49, 49};
    unsigned index = 0;
    int move_out = (step->extension >> 13) == FP_STORE && exception != FP_BSUN;
    int e3 = !move_out && (exception & (FP_OVFL | FP_UNFL | FP_INEX2 | FP_INEX1));
    unsigned size = e3 ? MJ_FPU_BUSY_FRAME : MJ_FPU_SHORT_FRAME;
    UWORD *frame = owner->fpu_frame, *end = frame + size / 2;

    for (unsigned bit = FP_BSUN; bit != exception; bit >>= 1)
        index++;
    trap->vector = vectors[index];
    trap->stacked_pc = exception == FP_BSUN ? step->pc : next;
    trap->completed = completed;
    trap->format = move_out ? 3 : 0;
    trap->ea = 0;

    /* Motorola 040 FPSP fpsp.h describes these offsets from the end of
       the frame. The fields below are derived from the instruction and
       status. Microsequencer state is outside this execution model. */
    memset(frame, 0, size);
    frame[0] = (UWORD)(0x4100u | (size - 4));
    end[-18] = exception == FP_BSUN ? 0 : step->extension;    /* CMDREG1B */
    end[-14] = e3 ? 0x0200u : 0x0400u;                      /* E_BYTE */
    if (move_out)
        end[-14] |= 0x0010u;                               /* T_BYTE: move out */
    end[-12] = dst.se;                                     /* FPTEMP */
    fpu_words(end - 10, 8, dst.sig);
    end[-6] = src.se;                                      /* ETEMP */
    fpu_words(end - 4, 8, src.sig);
    if (e3)
    {
        if (intermediate->sig)
        {
            unsigned exp = (unsigned)(intermediate->exponent + FP_BIAS);

            end[-38] = (UWORD)(intermediate->sign | (exp & 0x7FFFu));  /* WBTEMP */
            fpu_words(end - 36, 8, intermediate->sig);
            end[-20] = (UWORD)((intermediate->tail >> 1) << 8 |
                              (intermediate->tail & 1u) << 7);       /* GRS */
            end[-16] = (UWORD)(((exp >> 15) & 1u) << 4);                /* WB_BYTE */
        }
        fpu_words(end - 32, 4, owner->fpu.fpsr);             /* FPSR_SHADOW */
        fpu_words(end - 30, 4, step->pc);                    /* FPIARCU */
        end[-24] = step->extension & 0x0380u;              /* CMDREG3B: FP destination */
    }
    owner->fpu_frame_size = size;
    return MJ_FPU_EXCEPTION;
}

static LONG fpu_raise_bsun(struct M68KEngCPU *owner, const struct M68KEngFPUStep *step,
                           struct MJFPUTrap *trap)
{
    if (!fpu_run_route(trap))
        return M68KENG_ERR_UNSUPPORTED;
    owner->fpu.fpsr |= FP_BSUN | FP_AIOP;
    owner->fpu.fpiar = step->pc;
    return fpu_raise(owner, step, trap, FP_BSUN, step->pc, 0,
                     (struct HJFloat){0}, (struct HJFloat){0}, NULL);
}

static LONG fpu_cond_step(struct M68KEngCPU *owner, struct M68KEngFPUStep *step,
                          struct MJFPUTrap *trap)
{
    struct M68KEngFPUState *fpu = &owner->fpu;
    struct HJCpu *c = owner->tr;
    struct HJDec d = { .dom = owner->domain, .at = step->pc + 4 };
    unsigned opcode = step->opcode, mode = (opcode >> 3) & 7, reg = opcode & 7;
    unsigned form = opcode & 0xC0;
    unsigned predicate = form == 0x40 ? step->extension : opcode & 0x3F;
    unsigned status = 0;
    uint32_t next;
    int take, bsun;

    if (predicate >= 32)
        return M68KENG_ERR_UNSUPPORTED;
    if ((predicate & 16) && (fpu->fpsr & FP_NAN))
        status = FP_BSUN | FP_AIOP;
    bsun = (status & fpu->fpcr & FP_BSUN) != 0;
    take = fpu_condition(predicate, fpu->fpsr);
    if (form != 0x40) /* FBcc.W (including FNOP) or FBcc.L */
    {
        uint32_t disp = (uint32_t)(int32_t)(int16_t)step->extension;

        if (form == 0xC0)
            disp = (uint32_t)step->extension << 16 | fetch16(&d);
        if (d.bad)
            return M68KENG_ERR_UNSUPPORTED;
        if (bsun)
            return fpu_raise_bsun(owner, step, trap);
        next = take ? step->pc + 2 + disp : d.at;
        if (!fpu_run_route(trap) && (next & 1u))
            return M68KENG_ERR_UNSUPPORTED;
    }
    else if (mode == 1) /* FDBcc */
    {
        uint32_t base = d.at;
        int16_t disp = (int16_t)fetch16(&d);

        if (d.bad)
            return M68KENG_ERR_UNSUPPORTED;
        if (bsun)
            return fpu_raise_bsun(owner, step, trap);
        next = d.at;
        if (!take)
        {
            uint16_t count = (uint16_t)(step->d[reg] - 1);

            if (count != 0xFFFFu)
                next = base + (uint32_t)(int32_t)disp;
            if (!fpu_run_route(trap) && (next & 1u))
                return M68KENG_ERR_UNSUPPORTED;
            step->d[reg] = (step->d[reg] & 0xFFFF0000u) | count;
        }
    }
    else if (mode == 7 && reg >= 2 && reg <= 4) /* FTRAPcc */
    {
        if (reg == 2)
            fetch16(&d);
        else if (reg == 3)
            fetch32(&d);
        if (d.bad)
            return M68KENG_ERR_UNSUPPORTED;
        if (bsun)
            return fpu_raise_bsun(owner, step, trap);
        if (take)
        {
            if (!fpu_run_route(trap))
                return M68KENG_ERR_UNSUPPORTED;
            fpu->fpsr |= status;
            trap->vector = 7;
            trap->format = 2;
            trap->ea = 0;
            trap->stacked_pc = d.at;
            return MJ_FPU_EXCEPTION;
        }
        next = d.at;
    }
    else /* FScc.B */
    {
        struct HJEA ea;
        struct HJIndirect indirect = {0};
        unsigned value = take ? 0xFF : 0;
        unsigned stride = reg == 7 ? 2 : 1;

        if (!decode_ea_full(&d, mode, reg, 1, M_DALT, &ea, &indirect) || d.bad)
            return M68KENG_ERR_UNSUPPORTED;
        if (bsun)
            return fpu_raise_bsun(owner, step, trap);
        if (ea.mode == EA_DN)
            step->d[reg] = (step->d[reg] & 0xFFFFFF00u) | value;
        else
        {
            uint32_t addr;

            c->st->abort = 0;
            addr = fpu_address(c, step, &ea, &indirect, stride, NULL);
            mj_write(c, addr, 1, value, step->pc);
            if (c->st->abort)
                return M68KENG_ERR_STATE;
            if (ea.mode == EA_PRE)
                step->a[reg] = addr;
            else if (ea.mode == EA_POST)
                step->a[reg] = addr + stride;
        }
        next = d.at;
    }
    fpu->fpsr |= status;
    step->next_pc = next;
    return M68KENG_OK;
}

static LONG fpu_execute(struct M68KEngCPU *owner, struct M68KEngFPUStep *step, struct MJFPUTrap *trap);

/* An exception held from an earlier instruction, taken at the FP
   instruction at pc other than FSAVE and FRESTORE, with a format 0 frame
   for it; it does not run, so nothing of it but its opcode is needed.
   Only for a host that asked for delivery. */
static int mj_fpu_take_held(struct M68KEngCPU *owner, struct MJFPUTrap *trap, uint32_t pc)
{
    if (!owner->fpu_pending || !trap || !trap->deliver)
        return 0;
    trap->vector = owner->fpu_pending;
    trap->format = 0;
    trap->ea = 0;
    trap->stacked_pc = pc;
    trap->completed = 0;
    owner->fpu_pending = 0;
    return 1;
}

/* Both callers supply the opcode and its command or displacement word.
   Frames have an opcode followed immediately by any EA words. Only the
   external step has already fetched the first of those words. */
LONG mj_tr_fpu_step(struct M68KEngCPU *owner, struct M68KEngFPUStep *step, struct MJFPUTrap *trap)
{
    LONG result;

    if (mj_fpu_frame(step->opcode))
        return fpu_frame_step(owner, step, !fpu_run_route(trap));
    if (owner->fpu_pending)
        return mj_fpu_take_held(owner, trap, step->pc) ? MJ_FPU_EXCEPTION : M68KENG_ERR_UNSUPPORTED;
    /* An instruction that completed or took its FP exception leaves the
       FPU out of its reset state. A decline has had no effect. */
    result = fpu_execute(owner, step, trap);
    if (result == M68KENG_OK || result == MJ_FPU_EXCEPTION)
        owner->fpu_live = 1;
    return result;
}

static LONG fpu_execute(struct M68KEngCPU *owner, struct M68KEngFPUStep *step, struct MJFPUTrap *trap)
{
    static const unsigned sizes[] = {4, 4, 12, 0, 2, 8, 1, 0};
    static const uint32_t masks[] = {0x0000FFF0u, 0x0FFFFFF8u, 0xFFFFFFFFu};
    struct M68KEngFPUState *fpu = &owner->fpu;
    ULONG *controls[] = {&fpu->fpcr, &fpu->fpsr, &fpu->fpiar};
    struct HJCpu *c = owner->tr;
    struct HJDec d = { .dom = owner->domain, .at = step->pc + 4 };
    struct HJEA ea;
    struct HJIndirect indirect = {0};
    struct HJFloat value = {0}, src = {0}, dst = {0}, cosine = {0};
    struct HJFloatIntermediate intermediate = {0};
    uint16_t words[6] = {0};
    unsigned extension = step->extension, kind = extension >> 13;
    unsigned mode = (step->opcode >> 3) & 7, reg = step->opcode & 7;
    unsigned format = (extension >> 10) & 7, fp = (extension >> 7) & 7;
    unsigned operation = extension & 0x7F, trans = fpu_trans_exceptions(operation), trig = 0;
    int movecr = (extension & 0xFC00u) == 0x5C00u;
    unsigned precision = (fpu->fpcr >> 6) & 3;
    unsigned rounding = (fpu->fpcr >> 4) & 3, status = 0;
    unsigned size = sizes[format], allowed, stride, count;
    unsigned possible = FP_SNAN, exception = 0;
    uint32_t addr = 0, cc = 0, written = 0;
    ULONG *writeback = NULL;
    /* The test seam reports exceptions immediately. With delivery,
       only a move out reports its exception immediately. */
    const int report = fpu_run_route(trap) && trap->arithmetic;
    const int report_out = report || (trap && trap->deliver);
    /* With delivery, an enabled exception of a register destination is
       held for the next FP instruction instead. */
    const int hold = !report && trap && trap->deliver;
    int quotient = -1, completed = 1;
    int control = kind == FP_CONTROL_LOAD || kind == FP_CONTROL_STORE;
    int out = kind == FP_STORE || kind == FP_CONTROL_STORE;

    if (step->opcode & 0xC0u)
        return fpu_cond_step(owner, step, trap);
    if (kind == FP_MOVEM_LOAD || kind == FP_MOVEM_STORE)
        return fpu_movem_step(owner, step);

    /* FMOVECR has an immediate ROM selector in place of an operand. */
    if (movecr)
    {
        if ((step->opcode & 0x3Fu) || precision == 3)
            return M68KENG_ERR_UNSUPPORTED;
        if (operation != FP_ROM_ZERO &&
            (operation >= sizeof(fpu_rom) / sizeof(*fpu_rom) || !fpu_rom[operation].sig))
            return fpu_run_route(trap) ? MJ_FPU_FPSP : M68KENG_ERR_UNSUPPORTED;
    }
    else if (kind == FP_REG || kind == FP_LOAD)
    {
        if ((operation & 0x78) == FP_SINCOS)
            operation = FP_SINCOS;
        trig = fpu_trig_exceptions(operation);
        switch (operation)
        {
        case 0x41: case 0x45:  /* FSSQRT, FDSQRT */
            precision = (operation & 4) ? 2 : 1;
            operation = FP_SQRT;
            break;
        case 0x40: case 0x44:  /* FSMOVE, FDMOVE */
        case 0x58: case 0x5C:  /* FSABS, FDABS */
        case 0x5A: case 0x5E:  /* FSNEG, FDNEG */
        case 0x60: case 0x64:  /* FSDIV, FDDIV */
        case 0x62: case 0x66:  /* FSADD, FDADD */
        case 0x63: case 0x67:  /* FSMUL, FDMUL */
        case 0x68: case 0x6C:  /* FSSUB, FDSUB */
            precision = (operation & 4) ? 2 : 1;
            operation &= ~0x44u;
            break;
        case FP_MOVE: case FP_SQRT: case FP_ABS: case FP_NEG:
        case FP_DIV: case FP_ADD: case FP_MUL: case FP_SUB:
        case FP_CMP: case FP_TST: case FP_LOG2: case FP_TWOTOX:
        case FP_LOGNP1: case FP_ETOXM1: case FP_ETOX: case FP_TENTOX: case FP_LOGN: case FP_LOG10:
        case FP_SIN: case FP_COS: case FP_TAN: case FP_SINCOS:
        case FP_ATAN: case FP_ASIN: case FP_ACOS: case FP_ATANH:
        case FP_SINH: case FP_COSH: case FP_TANH:
        case FP_GETEXP: case FP_GETMAN: case FP_MOD: case FP_REM: case FP_SCALE:
            break;
        case FP_INT: case FP_INTRZ:  /* Experimental FPSP completion. */
            precision = 0;
            break;
        case FP_SGLMUL: case FP_SGLDIV:
            precision = 0;  /* Use fpu_sgl_format below, independent of FPCR. */
            break;
        default:
            return M68KENG_ERR_UNSUPPORTED;
        }
        if (operation == FP_TST && fp)
            return M68KENG_ERR_UNSUPPORTED;
        if (operation == FP_INT || operation == FP_INTRZ)
            possible |= FP_INEX2;
        else if (operation != FP_CMP && operation != FP_TST)
        {
            if (precision == 3)
                return M68KENG_ERR_UNSUPPORTED;
            if (trans || trig)
                possible |= trans | trig;
            else if (operation != FP_GETEXP && operation != FP_GETMAN)
            {
                possible |= FP_INEX2;
                if (operation != FP_LOG2)
                    possible |= FP_OVFL | FP_UNFL;
            }
        }
        if (operation == FP_ADD || operation == FP_SUB || operation == FP_MUL ||
            operation == FP_DIV || operation == FP_SQRT ||
            operation == FP_SGLMUL || operation == FP_SGLDIV || operation == FP_LOG2 ||
            operation == FP_GETEXP || operation == FP_GETMAN || operation == FP_SCALE ||
            operation == FP_MOD || operation == FP_REM)
            possible |= FP_OPERR;
        if (operation == FP_DIV || operation == FP_SGLDIV || operation == FP_LOG2)
            possible |= FP_DZ;
    }
    if (!movecr && kind == FP_REG)
    {
        if (step->opcode & 0x3F)
            return M68KENG_ERR_UNSUPPORTED;
        value.sig = fpu->fp_significand[format];
        value.se = fpu->fp_sign_exp[format];
    }
    else if (!movecr)
    {
        if (control)
        {
            if (!format || (extension & 0x3FF))
                return M68KENG_ERR_UNSUPPORTED;
            size = 4 * ((format >> 2) + ((format >> 1) & 1) + (format & 1));
        }
        else if ((kind != FP_LOAD && kind != FP_STORE) || !size || (out && operation))
            return M68KENG_ERR_UNSUPPORTED;

        allowed = out ? M_MALT : (M_DATA & ~(M(EA_DN) | M(EA_IMM)));
        if (size <= 4)
            allowed |= M(EA_DN);
        if (control && format == 1)
            allowed |= M(EA_AN);
        stride = size == 1 && reg == 7 ? 2 : size;
        count = size == 1 ? 1 : size / 2;

        if (!out && mode == 7 && reg == 4)
        {
            ea.mode = EA_IMM;
            for (unsigned i = 0; i < count; i++)
                words[i] = fetch16(&d);
        }
        else if (!decode_ea_full(&d, mode, reg, size, allowed, &ea, &indirect))
            return M68KENG_ERR_UNSUPPORTED;
        if (d.bad)
            return M68KENG_ERR_UNSUPPORTED;

        if (kind == FP_STORE)
        {
            uint64_t bits;

            value.sig = fpu->fp_significand[fp];
            value.se = fpu->fp_sign_exp[fp];
            src = value;
            if (format == FP_EXTENDED)
            {
                value = fpu_quiet(value, &status);
                if (!(value.se & 0x7FFF) && value.sig && !(value.sig & FP_INTEGER_BIT))
                    status |= FP_UNFL;
                words[0] = value.se;
                fpu_words(words + 2, 8, value.sig);
            }
            else
            {
                if (format == FP_SINGLE || format == FP_DOUBLE)
                {
                    const struct HJFloatFormat *fmt = &fpu_precision[format == FP_SINGLE ? 1 : 2];

                    value = fpu_round_float(value, fmt, rounding, &status, &intermediate);
                    bits = fpu_binary_bits(value, fmt);
                }
                else
                    bits = fpu_integer_bits(value, size, rounding, &status);
                fpu_words(words, size, bits);
            }
            exception = fpu_enabled_exception(status, fpu->fpcr);
            if (exception && !report_out)
                return M68KENG_ERR_UNSUPPORTED;
        }
        else if (out)
        {
            unsigned n = 0;

            for (unsigned i = 0; i < 3; i++)
                if (format & (4u >> i))
                {
                    fpu_words(words + n, 4, *controls[i] & masks[i]);
                    n += 2;
                }
        }

        c->st->abort = 0;
        if (ea.mode == EA_AN || ea.mode == EA_DN)
        {
            ULONG *dst = ea.mode == EA_AN ? &step->a[reg] : &step->d[reg];

            if (out)
            {
                uint32_t mask = UINT32_MAX >> (32 - 8 * size);

                *dst = (*dst & ~mask) | (uint32_t)fpu_bits(words, size);
            }
            else
                fpu_words(words, size, *dst);
        }
        else if (ea.mode != EA_IMM)
        {
            int guarded = !report && !hold && kind == FP_LOAD && (fpu->fpcr & possible);

            /* The prefetched route may have to decline after looking at
               the operand. Only a run() that reports arithmetic traps
               can report one after bus reads. */
            if (guarded && indirect.iis)
                return M68KENG_ERR_UNSUPPORTED;
            addr = fpu_address(c, step, &ea, &indirect, stride, NULL);
            if (c->st->abort)
                return M68KENG_ERR_STATE;
            if (guarded && !mj_direct(owner->domain, addr, size, M68KENG_RANGE_READ_HOST))
                return M68KENG_ERR_UNSUPPORTED;
            written = addr;
            fpu_transfer_memory(c, step->pc, addr, size, words, out, control && ea.mode == EA_PRE);
            if (c->st->abort)
                return M68KENG_ERR_STATE;  /* terminal, possibly partial transfers */
            if (ea.mode == EA_PRE || ea.mode == EA_POST)
            {
                writeback = &step->a[reg];
                if (ea.mode == EA_POST)
                    addr += stride;
            }
        }

        if (control && !out)
        {
            unsigned n = 0;

            for (unsigned i = 0; i < 3; i++)
                if (format & (4u >> i))
                {
                    *controls[i] = (uint32_t)fpu_bits(words + n, 4) & masks[i];
                    n += 2;
                }
        }
        else if (!out)
        {
            if (format == FP_EXTENDED)
            {
                value.se = words[0];
                value.sig = fpu_bits(words + 2, 8);
            }
            else
                value = fpu_decode_scalar(format, fpu_bits(words, size), size);
        }
    }

    if (!control)
    {
        if (!out)
        {
            int write_result;

            dst = (struct HJFloat){fpu->fp_significand[fp], fpu->fp_sign_exp[fp]};
            src = value;
            if (movecr)
                value = fpu_movecr(operation, &fpu_precision[precision], rounding,
                                   &status, &intermediate);
            else if (operation == FP_CMP)
                cc = fpu_compare(dst, value, &status);
            else if (operation == FP_TST)
                cc = fpu_cc(fpu_quiet(value, &status));
            else if (operation == FP_ADD || operation == FP_SUB)
                value = fpu_add(dst, value, operation == FP_SUB, &fpu_precision[precision],
                                rounding, &status, &intermediate);
            else if (operation == FP_MUL)
                value = fpu_mul(dst, value, &fpu_precision[precision], rounding,
                                &status, &intermediate);
            else if (operation == FP_DIV)
                value = fpu_div(dst, value, &fpu_precision[precision], rounding,
                                &status, &intermediate);
            else if (operation == FP_SGLMUL)
                value = fpu_mul(dst, value, &fpu_sgl_format, rounding,
                                &status, &intermediate);
            else if (operation == FP_SGLDIV)
                value = fpu_div(dst, value, &fpu_sgl_format, rounding,
                                &status, &intermediate);
            else if (operation == FP_INT || operation == FP_INTRZ)
                value = fpu_round_integer(value, operation == FP_INTRZ ? FP_TO_ZERO : rounding,
                                          &status);
            else if (operation == FP_LOG2)
                value = fpu_log2(value, &fpu_precision[precision], rounding, &status, &intermediate);
            else if (operation == FP_TWOTOX)
                value = fpu_twotox(value, &fpu_precision[precision], rounding, &status, &intermediate);
            else if (trig)
                value = fpu_trigonometric(value, operation, &cosine, &fpu_precision[precision],
                                           rounding, &status, &intermediate);
            else if (trans)
            {
                const struct HJFloatFormat *fmt = &fpu_precision[precision];

                /* The 68040 FPSP reference left narrow denormals
                   unnormalized for these operations. It normalized
                   them for FSCALE, FMOD and FREM. */
                if (operation == FP_ETOX || operation == FP_ETOXM1 || operation == FP_TENTOX)
                    value = fpu_exponential(value, operation, fmt, rounding,
                                             &status, &intermediate);
                else
                    value = fpu_logarithm(value, operation, fmt, rounding, &status, &intermediate);
            }
            else if (operation == FP_GETEXP || operation == FP_GETMAN)
                value = fpu_extract(value, operation == FP_GETMAN, &status);
            else if (operation == FP_SCALE)
                value = fpu_scale(dst, value, &fpu_precision[precision], rounding,
                                  &status, &intermediate);
            else if (operation == FP_MOD || operation == FP_REM)
                value = fpu_remainder(dst, value, operation == FP_REM, &fpu_precision[precision],
                                       rounding, &status, &intermediate, &quotient);
            else if (operation == FP_SQRT)
                value = fpu_sqrt(value, &fpu_precision[precision], rounding,
                                &status, &intermediate);
            else
            {
                if (!fpu_is_nan(value))
                {
                    if (operation == FP_ABS)
                        value.se &= 0x7FFF;
                    else if (operation == FP_NEG)
                        value.se ^= 0x8000;
                }
                value = fpu_round_float(value, &fpu_precision[precision], rounding,
                                &status, &intermediate);
            }
            exception = fpu_enabled_exception(status, fpu->fpcr);
            if (exception && !report && !hold)
                return M68KENG_ERR_UNSUPPORTED;
            if (hold)
            {
                /* As behind the FPSP: SNAN, OPERR and DZ leave the
                   destination, OVFL and UNFL write the default result,
                   INEX the rounded one; the condition codes are those
                   of that result either way. */
                write_result = !(exception & (FP_SNAN | FP_OPERR | FP_DZ));
            }
            else
            {
                /* The fpu_traps test seam (without delivery) stops before
                   the FPSP runs: a trapped register operation writes a
                   result only when rounding completed and inexact was
                   selected. */
                completed = !exception || (exception & (FP_INEX1 | FP_INEX2));
                write_result = completed;
            }
            if ((hold || completed) && (movecr || (operation != FP_CMP && operation != FP_TST)))
            {
                cc = fpu_cc(value);
                if (write_result)
                {
                    if (trig && operation == FP_SINCOS)
                    {
                        unsigned fpc = extension & 7;

                        fpu->fp_significand[fpc] = cosine.sig;
                        fpu->fp_sign_exp[fpc] = cosine.se;
                    }
                    fpu->fp_significand[fp] = value.sig;
                    fpu->fp_sign_exp[fp] = value.se;
                }
            }
        }
        /* Write the remainder's quotient byte even when an exception
           preserves FPn. Invalid operands and NaNs leave it zero. */
        if (quotient >= 0)
            fpu->fpsr = (fpu->fpsr & ~0x00FF0000u) | (uint32_t)quotient << 16;
        fpu_update_status(fpu, cc, out || !completed, status, step->pc);
    }
    if (writeback)
        *writeback = addr;
    if (exception)
    {
        LONG raised = fpu_raise(owner, step, trap, exception, d.at, completed, src, dst, &intermediate);

        if (trap->format == 3)
            trap->ea = written;
        if (!hold || out)
            return raised;
        /* the instruction completed; its frame waits for FSAVE */
        owner->fpu_pending = trap->vector;
    }
    step->next_pc = d.at;
    return M68KENG_OK;
}

/* A step with delivery reports a move-out exception after the store or
   a held exception before executing the instruction. */
LONG mj_tr_fpu_step_prefetched(struct M68KEngCPU *owner, struct M68KEngFPUStep *step)
{
    struct MJFPUTrap trap = {0};
    const int tail = step->size_of >= M68KENG_FPU_V12_SIZE_STEP;
    LONG result;

    trap.prefetched = 1;
    trap.deliver = owner->domain->fpu_exc && tail;
    result = mj_tr_fpu_step(owner, step, &trap);
    owner->tr->st->yield = 0;
    owner->tr->st->limit = mj_fast_limit(owner->domain);
    if (result == MJ_FPU_EXCEPTION)
    {
        step->vector = trap.vector;
        step->format = trap.format;
        step->stacked_pc = trap.stacked_pc;
        step->ea = trap.ea;
        if (trap.completed)
            step->next_pc = trap.stacked_pc;
        return M68KENG_OK;
    }
    if (result == M68KENG_OK && tail)
        step->vector = step->format = step->stacked_pc = step->ea = 0;
    return result;
}

static LONG mj_fpu_from_block(struct M68KEngCPU *owner, uint32_t pc, UWORD opcode,
                              UWORD extension, struct MJFPUTrap *trap)
{
    struct HJState *st = owner->tr->st;
    struct M68KEngFPUStep step;
    LONG result;

    step.size_of = sizeof(step);
    step.pc = pc;
    memcpy(step.d, st->d, sizeof(step.d));
    memcpy(step.a, st->a, sizeof(step.a));
    step.sr = (UWORD)mj_tr_get_reg(owner, M68KENG_REG_SR);
    step.opcode = opcode;
    step.extension = extension;
    result = mj_tr_fpu_step(owner, &step, trap);
    if (result == M68KENG_OK || result == MJ_FPU_EXCEPTION)
    {
        memcpy(st->d, step.d, sizeof(step.d));
        memcpy(st->a, step.a, sizeof(step.a));
        if (result == M68KENG_OK)
            st->pc = step.next_pc;
    }
    return result;
}

/* The F-line encodings of 68040 integer-unit instructions: CINV, CPUSH,
   MOVE16. They are no Line-F exception on a 68040; this engine does not
   execute them. */
static int mj_040_integer_fline(uint16_t op)
{
    return (op & 0xFF00u) == 0xF400u || (op & 0xFFE0u) == 0xF600u || (op & 0xFFF8u) == 0xF620u;
}

/* A fault exit: the instruction at pc was not executed. An exception is
   reported only where it is certain; anything else is UNSUPPORTED, which
   the contract always allows. */
static void mj_classify(const struct M68KEngDomain *dom, struct M68KEngExit *x, uint32_t pc, ULONG retired)
{
    struct HJInsn in;
    uint16_t op = (uint16_t)mj_opcode(dom, pc);

    decode_backend(dom, pc, &in, 1);
    if (in.kind == K_FAULT && in.why && strcmp(in.why, "fetch outside guest memory") == 0)
    {
        mj_exit(x, M68KENG_STOP_PC_OUTSIDE, pc, retired);
        x->address = in.bad_at;
        return;
    }
    mj_exit(x, M68KENG_STOP_EXCEPTION, pc, retired);
    x->opcode = op;
    if (in.kind == K_DIVW || in.kind == K_DIVL)
    {
        x->vector = 5;
        mj_text(x, "divide by zero");
    }
    else if (op == 0x4AFCu)
    {
        x->vector = 4;
        mj_text(x, "ILLEGAL");
    }
    else if ((op & 0xFFF0u) == 0x4E40u)
    {
        x->vector = 32u + (op & 15u);
        mj_text(x, "TRAP");
    }
    else if ((op & 0xF000u) == 0xF000u && !mj_040_integer_fline(op))
    {
        x->vector = 11;
        mj_text(x, "Line-F");
    }
    else
    {
        x->reason = M68KENG_STOP_UNSUPPORTED;
        mj_text(x, in.why ? in.why : "unexpected fault exit");
    }
}

static int mj_at_aline(const struct M68KEngDomain *dom, uint32_t pc)
{
    return !(pc & 1) && mj_fetchable(dom, pc) && (mj_opcode(dom, pc) & 0xF000u) == 0xA000u;
}

/* A code write alone returns to lookup in this run. Restore the fast
   path before entering another block. */
static int mj_end_slice(const struct M68KEngDomain *dom, struct HJState *st,
                        struct M68KEngExit *x, ULONG retired, ULONG budget)
{
    if (retired >= budget)
        mj_exit(x, M68KENG_STOP_BUDGET, st->pc, retired);
    else if (!st->yield)
        return 0;
    else if (!(st->yield & MJ_YIELD_MMIO))
    {
        st->yield = 0;
        st->limit = mj_fast_limit(dom);
        return 0;
    }
    else if (mj_at_aline(dom, st->pc))
    {
        mj_exit(x, M68KENG_STOP_ALINE, st->pc, retired);
        x->opcode = mj_opcode(dom, st->pc);
    }
    else
        mj_exit(x, M68KENG_STOP_BUDGET, st->pc, retired);
    return 1;
}

/* One run: blocks are entered one at a time (slice budget 1), so the count
   of retired instructions is exact: a whole block when it ends through the
   lookup or the budget, the instructions before the exit PC otherwise. No
   block starts once budget instructions have retired. */
void mj_tr_run(struct M68KEngCPU *owner, ULONG budget, struct M68KEngExit *x, int deliver)
{
    struct HJCpu *c = owner->tr;
    struct HJBackend *b = c->b;
    const struct M68KEngDomain *dom = owner->domain;
    struct HJState *st = c->st;
    ULONG retired = 0;

    st->abort = 0;
    st->yield = 0;
    st->limit = mj_fast_limit(dom);
    c->declined = 0;
    hjb_sync();
    for (;;)
    {
        uint32_t pc = st->pc, reason;
        ULONG opcode = 0;
        struct HJBlock *blk;
        int whole;

        if (pc & 1)
        {
            mj_exit(x, M68KENG_STOP_EXCEPTION, pc, retired);
            x->vector = 3;
            mj_text(x, "odd PC");
            break;
        }
        if (!mj_fetchable(dom, pc))
        {
            mj_exit(x, M68KENG_STOP_PC_OUTSIDE, pc, retired);
            x->address = pc;
            break;
        }
        /* An FP instruction begins in C after the preceding block has
           committed its integer registers. No FP code is emitted. */
        if (dom->fpu_enabled)
            opcode = mj_opcode(dom, pc);
        if (mj_fpu_candidate((UWORD)opcode))
        {
            struct MJFPUTrap trap = {0};
            int frame = mj_fpu_frame((UWORD)opcode);
            UWORD extension = 0;
            LONG result;

            trap.arithmetic = dom->fpu_traps;
            trap.deliver = deliver;
            /* a held exception first, as the step takes it: the
               instruction does not run, so its command word is not read */
            if (!frame && mj_fpu_take_held(owner, &trap, pc))
                result = MJ_FPU_EXCEPTION;
            else
            {
                if (!frame && !mj_fetchable(dom, pc + 2))
                {
                    mj_exit(x, M68KENG_STOP_UNSUPPORTED, pc, retired);
                    x->opcode = opcode;
                    break;
                }
                if (!frame)
                    extension = (UWORD)mj_opcode(dom, pc + 2);
                result = mj_fpu_from_block(owner, pc, (UWORD)opcode, extension, &trap);
            }
            if (result == M68KENG_OK)
            {
                retired++;
                if (mj_end_slice(dom, st, x, retired, budget))
                    break;
                continue;
            }
            if (result == MJ_FPU_EXCEPTION)
            {
                mj_exit(x, M68KENG_STOP_EXCEPTION, pc, retired + trap.completed);
                x->opcode = opcode;
                x->vector = trap.vector;
                x->address = trap.stacked_pc;
                x->format = trap.format;
                x->ea = trap.ea;
                mj_text(x, trap.vector == 7 ? "FTRAPcc" : "enabled FPU exception");
                break;
            }
            if (result == MJ_FPU_FPSP)
            {
                mj_exit(x, M68KENG_STOP_UNSUPPORTED, pc, retired);
                x->opcode = opcode;
                mj_text(x, "68040 unimplemented FPU instruction requires FPSP");
                break;
            }
            if (result != M68KENG_ERR_UNSUPPORTED)
            {
                mj_exit(x, M68KENG_STOP_HOST, pc, retired);
                mj_text(x, "an FPU host access asked to stop");
                break;
            }
            if (frame)
            {
                mj_exit(x, M68KENG_STOP_UNSUPPORTED, pc, retired);
                x->opcode = opcode;
                mj_text(x, "FPU frame or addressing mode outside the library JIT model");
            }
            else
                mj_classify(dom, x, pc, retired);
            break;
        }
        blk = get_block(c, pc);
        if (!blk)
        {
            mj_exit(x, M68KENG_STOP_FAULT, pc, retired);
            mj_text(x, "translation failed");
            break;
        }
        b->stats.enters++;
        reason = b->enter(st, blk->code);
        if (reason < HJ_EXIT_COUNT)
            b->stats.exits[reason]++;
        /* A call has already set the target PC and retired the whole
           block. Otherwise a code write can stop at the store's next
           PC, even through a decoded A-line or fault there. Discard
           that decode and look up the PC anew. An abort still wins. */
        whole = reason == HJ_EXIT_BUDGET || reason == HJ_EXIT_LOOKUP;
        retired += whole ? blk->ninsns : count_before(blk, st->pc);
        if (whole || ((st->yield & MJ_YIELD_CODE) && reason != HJ_EXIT_ABORT))
        {
            if (mj_end_slice(dom, st, x, retired, budget))
                break;
            continue;
        }
        if (reason == HJ_EXIT_YIELD)
        {
            mj_exit(x, M68KENG_STOP_BUDGET, st->pc, retired);
            break;
        }
        if (reason == HJ_EXIT_LINEA)
        {
            mj_exit(x, M68KENG_STOP_ALINE, st->pc, retired);
            x->opcode = mj_opcode(dom, st->pc);
            break;
        }
        if (reason == HJ_EXIT_ABORT)
        {
            mj_exit(x, M68KENG_STOP_HOST, st->pc, retired);
            mj_text(x, "a host access asked to stop");
            break;
        }
        if (c->declined)
        {
            /* a divisor probe ended the block at the division: nothing of
               it done and no host call made (contract, section 6) */
            c->declined = 0;
            mj_exit(x, M68KENG_STOP_UNSUPPORTED, st->pc, retired);
            x->opcode = mj_opcode(dom, st->pc);
            mj_text(x, "divisor read through the host");
            break;
        }
        /* A cached BASE block may still end at the old Line-F stub
           when the host fixture enables the helper on a live domain. */
        pc = st->pc;
        if (dom->fpu_enabled && mj_fpu_candidate((UWORD)mj_opcode(dom, pc)))
        {
            if (retired >= budget || st->yield)
            {
                mj_exit(x, M68KENG_STOP_BUDGET, pc, retired);
                break;
            }
            continue;
        }
        mj_classify(dom, x, pc, retired);
        break;
    }
    st->yield = 0;
    st->limit = mj_fast_limit(dom);
}
