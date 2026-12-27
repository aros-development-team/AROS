/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the private interface between the operations of
    the interface (m68kjit_engine.c) and the translator (m68kjit_translate.c).
    Nothing here is part of the interface with m68kemu.library.
*/

#ifndef M68KJIT_INTERN_H
#define M68KJIT_INTERN_H

#include <stddef.h>
#include <stdint.h>
#include "m68kemu_engine.h"         /* the interface, in rom/m68kemu */

/* The translator's state of a domain (code memory, glue, blocks) and of a
   CPU (registers, page flags); m68kjit_translate.c defines them. */
struct HJBackend;
struct HJCpu;

/* The inline access check works on 4 KiB pages of guest memory. */
#define M68KJIT_PAGE_SHIFT      12
#define M68KJIT_PAGE_READ_HOST  0x01u   /* a READ_HOST range touches the page */
#define M68KJIT_PAGE_WRITE_HOST 0x02u   /* WRITE_HOST or translated code */

/* The translator's largest block, which the engine declares as
   max_block_insns. */
#define M68KJIT_BLOCK_INSNS 64

/* Cumulative counts, 64 bits, saturating; get_stats saturates them again
   to the widths of struct M68KEngStats. */
struct M68KJitCounters
{
    uint64_t blocks, insns, runs, invalidations, code_resets, retired;
};

struct M68KEngDomain
{
    const struct M68KEngHost *host;
    APTR host_domain;
    struct M68KEngMap *map;
    /* The map as last checked. base and size are those of domain_create
       for the whole life of the domain. */
    ULONG map_generation;
    UBYTE *base;
    ULONG size;
    ULONG num_ranges;
    struct M68KEngRange ranges[M68KENG_MAX_RANGES];
    UBYTE *pages;                 /* M68KJIT_PAGE_* of each 4 KiB page */
    ULONG npages;
    uint32_t epoch;               /* last possible change to translated code */
#ifdef M68KJIT_TEST_SEAMS
    unsigned long comparisons;    /* saved intervals compared on stale hits */
#endif
    ULONG cpus;                   /* live CPU objects */
    int busy;                     /* inside run() or fpu_step() */
    int fpu_enabled;              /* the FPU profile: domain_create for BASE | FPU, or the host tests */
    /* Set only by host tests: run() reports an enabled arithmetic FP
       exception after its effects. Without it run() declines such an
       instruction before any effect, as the prefetched step does. */
    int fpu_traps;
    /* M68KENG_CAP_FPU_EXC: an enabled exception of a move out is reported
       after its store, in run() and in the step; one of a register
       destination is held and reported at the next FP instruction. */
    int fpu_exc;
    struct M68KJitCounters counters;
    struct HJBackend *code;
};

/* Experimental MC68040 revision $41 internal state. */
#define MJ_FPU_SHORT_FRAME 52
#define MJ_FPU_BUSY_FRAME 100

struct MJFPUTrap;

struct M68KEngCPU
{
    struct M68KEngDomain *domain;
    APTR host_cpu;
    struct HJCpu *tr;
    struct M68KEngFPUState fpu;
    unsigned fpu_frame_size;
    UWORD fpu_frame[MJ_FPU_BUSY_FRAME / 2];
    /* Clear while the FPU is in its reset state: on a new CPU and after
       FRESTORE of a null frame. Any other FP instruction, or a snapshot
       import, sets it. FSAVE then writes an idle frame, not a null one. */
    int fpu_live;
    /* The vector of an enabled exception of a register destination, held
       for the next FP instruction other than FSAVE and FRESTORE; 0 for
       none. FSAVE, FRESTORE and a snapshot import clear it. */
    unsigned fpu_pending;
};

/* The reset image of the 68040 FPU: FP0 through FP7 quiet NaNs with all
   significand bits set, FPCR, FPSR and FPIAR zero. A new CPU starts with
   it and FRESTORE of a null frame returns to it. */
static inline void mj_fpu_reset(struct M68KEngFPUState *fpu)
{
    for (unsigned i = 0; i < 8; i++)
    {
        fpu->fp_sign_exp[i] = 0x7FFF;
        fpu->fp_significand[i] = UINT64_MAX;
    }
    fpu->fpcr = fpu->fpsr = fpu->fpiar = 0;
}

#ifdef __cplusplus
extern "C" {
#endif

/* The engine's table for an ABI major, or NULL: what the library function
   M68KJit_GetEngine (LVO -30) returns on AROS; host builds call it directly. */
const struct M68KEngOps *M68KJit_GetEngineTable(ULONG abi_major);

/* m68kjit_engine.c */
void *mj_alloc(size_t size);            /* zeroed; NULL on failure */
void mj_free(void *p, size_t size);     /* NULL is ignored */
void mj_count(uint64_t *counter, uint64_t n);
/* Coprocessor ID 1, save and restore have no command word. */
static inline int mj_fpu_frame(UWORD opcode)
{
    return (opcode & 0xFF80u) == 0xF300u;
}

/* Coprocessor ID 1, general, conditional, save and restore classes. */
static inline int mj_fpu_candidate(UWORD opcode)
{
    return (opcode & 0xFF00u) == 0xF200u || mj_fpu_frame(opcode);
}

/* m68kjit_translate.c: the translator as the engine uses it */
LONG mj_tr_fpu_step(struct M68KEngCPU *cpu, struct M68KEngFPUStep *step, struct MJFPUTrap *trap);
/* fpu_step() of the interface, after its checks: the caller's step */
LONG mj_tr_fpu_step_prefetched(struct M68KEngCPU *cpu, struct M68KEngFPUStep *step);
int mj_tr_runs(void);
#ifdef M68KJIT_TEST_SEAMS
unsigned long m68kjit_test_slow_accesses(const struct M68KEngDomain *dom);
const char *mj_tr_exec_memory_kind(void);       /* for a line of the host checks */
int mj_tr_encoder_self_test(char *message, unsigned long size);
#endif
LONG mj_tr_domain_create(struct M68KEngDomain *dom);   /* M68KENG_OK, ERR_NOHOST, ERR_NOMEM */
void mj_tr_domain_destroy(struct M68KEngDomain *dom);
ULONG mj_tr_code_bytes(const struct M68KEngDomain *dom);
LONG mj_tr_cpu_create(struct M68KEngCPU *cpu);          /* M68KENG_OK, ERR_NOMEM */
void mj_tr_cpu_destroy(struct M68KEngCPU *cpu);
ULONG mj_tr_get_reg(const struct M68KEngCPU *cpu, ULONG reg);
LONG mj_tr_set_reg(struct M68KEngCPU *cpu, ULONG reg, ULONG value);
void mj_tr_invalidate(struct M68KEngDomain *dom);
/* After a new map generation is taken: drops every translation of the
   domain, whatever its guest bytes. */
void mj_tr_map_changed(struct M68KEngDomain *dom);
/* Writes every version 1 member of exit but size_of, which the caller has
   zeroed; the map and the pages are current. */
void mj_tr_run(struct M68KEngCPU *cpu, ULONG budget, struct M68KEngExit *exit, int deliver);

#ifdef M68KJIT_TEST_SEAMS
/* Host test build only: the n-th allocation from now (mj_alloc or the
   executable memory) fails, 0 for none; live counts; a counter preset. */
extern long m68kjit_test_fail_alloc_at;
extern long m68kjit_test_allocs_live;
extern long m68kjit_test_exec_live;
int mj_test_fail_next(void);
void m68kjit_test_preset_counters(struct M68KEngDomain *dom, uint64_t counts, uint64_t retired);
static inline void m68kjit_test_enable_fpu(struct M68KEngDomain *dom)
{
    dom->fpu_enabled = 1;
    dom->fpu_traps = 1;
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* M68KJIT_INTERN_H */
