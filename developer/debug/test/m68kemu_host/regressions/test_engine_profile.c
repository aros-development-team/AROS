/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for the engine selection of m68kemu.library: the
    profile the host asks of the engine's tables.
*/

#include <stdio.h>
#include <string.h>

#include "m68kemu_engine.h"

struct Library
{
    int unused;
};

struct M68KEmuContext
{
    struct Library *eng_base;
    struct M68KEngHost eng_host;
    struct M68KEngMap eng_map;
    LONG eng_status;
    const struct M68KEngOps *eng_ops;
    struct M68KEngDomain *eng_domain;
    ULONG eng_caps;
};

static struct Library library;
static struct M68KEngOps table;
static ULONG asked_caps, asked_profile;

#define OpenLibrary(name, version) (&library)

static const struct M68KEngOps *eng_table(struct Library *base)
{
    return base == &library ? &table : NULL;
}

static BOOL m68k_engine_map(struct M68KEmuContext *ctx)
{
    return TRUE;
}

static ULONG M68KEmu_EngineRead(APTR d, APTR c, ULONG addr, ULONG width, ULONG pc, ULONG *value)
{
    *value = 0;
    return 0;
}

static ULONG M68KEmu_EngineWrite(APTR d, APTR c, ULONG addr, ULONG width, ULONG value, ULONG pc)
{
    return 0;
}

static void eng_log(APTR host_domain, CONST_STRPTR text)
{
}

static LONG t_domain_create(const struct M68KEngHost *host, APTR host_domain, struct M68KEngMap *map,
                            ULONG required_caps, struct M68KEngDomain **domain)
{
    asked_caps = required_caps;
    asked_profile = host->fpu_profile;
    *domain = (struct M68KEngDomain *)&library;
    return M68KENG_OK;
}

static LONG t_destroy(struct M68KEngDomain *d) { return M68KENG_OK; }
static LONG t_invalidate(struct M68KEngDomain *d, ULONG a, ULONG s) { return M68KENG_OK; }
static LONG t_cpu_create(struct M68KEngDomain *d, APTR h, struct M68KEngCPU **c) { return M68KENG_OK; }
static LONG t_cpu_destroy(struct M68KEngCPU *c) { return M68KENG_OK; }
static LONG t_get_reg(struct M68KEngCPU *c, ULONG r, ULONG *v) { return M68KENG_OK; }
static LONG t_set_reg(struct M68KEngCPU *c, ULONG r, ULONG v) { return M68KENG_OK; }
static LONG t_run(struct M68KEngCPU *c, ULONG b, struct M68KEngExit *x) { return M68KENG_OK; }
static LONG t_stats(struct M68KEngDomain *d, struct M68KEngStats *s) { return M68KENG_OK; }
static LONG t_fpu_get(struct M68KEngCPU *c, struct M68KEngFPUState *s) { return M68KENG_OK; }
static LONG t_fpu_set(struct M68KEngCPU *c, const struct M68KEngFPUState *s) { return M68KENG_OK; }
static LONG t_fpu_step(struct M68KEngCPU *c, struct M68KEngFPUStep *s) { return M68KENG_OK; }

#include "engine-open.inc"

static const struct M68KEngOps fpu_table =
{
    sizeof(struct M68KEngOps), M68KENG_ABI_MAJOR, M68KENG_ABI_MINOR_FPU,
    M68KENG_CAP_BASE | M68KENG_CAP_FPU, 16, (CONST_STRPTR)"stand-in",
    t_domain_create, t_destroy, t_invalidate, t_cpu_create, t_cpu_destroy,
    t_get_reg, t_set_reg, t_run, t_stats, M68KENG_FPU_PROFILE_68040,
    t_fpu_get, t_fpu_set, t_fpu_step
};

static int failures;

static void expect(const char *name, ULONG caps, ULONG profile)
{
    struct M68KEmuContext ctx;
    const char *why;

    memset(&ctx, 0, sizeof(ctx));
    asked_caps = asked_profile = 0xFFFFFFFFu;
    why = eng_open(&ctx);
    if (why || ctx.eng_ops != &table || asked_caps != caps || asked_profile != profile ||
        ctx.eng_host.fpu_profile != profile || ctx.eng_caps != caps)
    {
        printf("FAIL %s: asked caps %lx profile %lx (%s)\n", name, (unsigned long)asked_caps,
               (unsigned long)asked_profile, why ? why : "opened");
        failures++;
    }
    else
        printf("ok   %s\n", name);
}

int main(void)
{
    const ULONG base = M68KENG_CAP_BASE, fpu = M68KENG_CAP_BASE | M68KENG_CAP_FPU;

    table = fpu_table;
    expect("an engine with the 68040 FPU profile: BASE | FPU", fpu, M68KENG_FPU_PROFILE_68040);
    table = fpu_table;
    table.fpu_step = NULL;
    expect("no fpu_step: BASE", base, M68KENG_FPU_PROFILE_NONE);
    table = fpu_table;
    table.fpu_get_state = NULL;
    expect("no fpu_get_state: BASE", base, M68KENG_FPU_PROFILE_NONE);
    table = fpu_table;
    table.caps = M68KENG_CAP_BASE;
    expect("no FPU capability: BASE", base, M68KENG_FPU_PROFILE_NONE);
    table = fpu_table;
    table.fpu_profile = M68KENG_FPU_PROFILE_NONE;
    expect("no offered profile: BASE", base, M68KENG_FPU_PROFILE_NONE);
    table = fpu_table;
    table.abi_minor = M68KENG_ABI_MINOR_BASE;
    expect("interface 1.0: BASE", base, M68KENG_FPU_PROFILE_NONE);
    table = fpu_table;
    table.size_of = M68KENG_V1_SIZE_OPS;
    expect("a 1.0 table: BASE", base, M68KENG_FPU_PROFILE_NONE);
    table = fpu_table;
    table.abi_minor = M68KENG_ABI_MINOR_FPU_EXC;
    table.caps |= M68KENG_CAP_FPU_EXC;
    expect("an engine of 1.2 with FPU exception delivery: BASE | FPU | FPU_EXC",
           fpu | M68KENG_CAP_FPU_EXC, M68KENG_FPU_PROFILE_68040);
    table = fpu_table;
    table.caps |= M68KENG_CAP_FPU_EXC;
    expect("delivery offered by a 1.1 engine: BASE | FPU", fpu, M68KENG_FPU_PROFILE_68040);
    table = fpu_table;
    table.abi_minor = M68KENG_ABI_MINOR_FPU_EXC;
    expect("a 1.2 engine without delivery: BASE | FPU", fpu, M68KENG_FPU_PROFILE_68040);
    table = fpu_table;
    table.abi_minor = M68KENG_ABI_MINOR_FPU_EXC;
    table.caps |= M68KENG_CAP_FPU_EXC;
    table.fpu_step = NULL;
    expect("delivery without the FPU profile: BASE", base, M68KENG_FPU_PROFILE_NONE);
    printf("engine profile selection: %d failed\n", failures);
    return failures ? 1 : 0;
}
