/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for dispatching graphics GELS calls from 68k code.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;

#define TRUE 1
#define FALSE 0

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
};

struct fx_cpu { ULONG a[8], d[8]; };
struct fx_thunk_entry
{
    unsigned lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

#define THUNK_A(n) (((struct fx_cpu *)cpu)->a[n])
#define THUNK_D(n) (((struct fx_cpu *)cpu)->d[n])
#define THUNK_PTR(n) fx_guest_ptr(ctx, THUNK_A(n))
#define m68k_to_host_or_shadow fx_guest_ptr
#define resolve_rp fx_guest_ptr
#define m68k_low_write_trap fx_low_write_trap

enum
{
    fx_memory_size = 0x800, fx_guard_size = 16,
    fx_head = 0x422, fx_tail = 0x4a2, fx_info = 0x522,
    fx_vsprite_size = 60, fx_gelsinfo_size = 38,
    fx_init_gels = 120, fx_get_gbuffers = 168, fx_last_vector = 600,
};

static UBYTE fx_memory[fx_memory_size + fx_guard_size];
static UBYTE fx_expected[sizeof(fx_memory)];
static unsigned fx_native_calls[fx_last_vector + 1];
static unsigned fx_failures;
static struct M68KEmuContext fx_context = { fx_memory, fx_memory_size, TRUE };
static const unsigned fx_vectors[] = {
    96, 102, 108, 114, fx_init_gels, 126, 132, 138, 144, 150,
    156, 162, fx_get_gbuffers, 174, fx_last_vector,
};

static void *fx_guest_ptr(struct M68KEmuContext *ctx, ULONG addr)
{
    return addr && addr < ctx->mem_size ? ctx->mem + addr : NULL;
}

static void fx_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *reason)
{
    (void)ctx;
    fprintf(stderr, "Protected write at 0x%lx (%s)\n", (unsigned long)addr, reason);
    ++fx_failures;
}

struct Bob;
struct VSprite;
struct RastPort;
struct ViewPort;
struct GelsInfo;
struct AnimOb;

/* Count native dispatches without dereferencing any program data. */
#define FX_NATIVE_VOID(name, vector, parameters, discard) \
    static void fx_##name parameters { discard; ++fx_native_calls[vector]; }

FX_NATIVE_VOID(AddBob, 96, (struct Bob *bob, struct RastPort *rp), (void)bob; (void)rp)
FX_NATIVE_VOID(AddVSprite, 102, (struct VSprite *vs, struct RastPort *rp), (void)vs; (void)rp)
FX_NATIVE_VOID(DoCollision, 108, (struct RastPort *rp), (void)rp)
FX_NATIVE_VOID(DrawGList, 114, (struct RastPort *rp, struct ViewPort *vp), (void)rp; (void)vp)
FX_NATIVE_VOID(InitGels, fx_init_gels, (struct VSprite *head, struct VSprite *tail,
               struct GelsInfo *info), (void)head; (void)tail; (void)info)
FX_NATIVE_VOID(InitMasks, 126, (struct VSprite *vs), (void)vs)
FX_NATIVE_VOID(RemIBob, 132, (struct Bob *bob, struct RastPort *rp, struct ViewPort *vp),
               (void)bob; (void)rp; (void)vp)
FX_NATIVE_VOID(RemVSprite, 138, (struct VSprite *vs), (void)vs)
FX_NATIVE_VOID(SetCollision, 144, (ULONG num, APTR routine, struct GelsInfo *info),
               (void)num; (void)routine; (void)info)
FX_NATIVE_VOID(SortGList, 150, (struct RastPort *rp), (void)rp)
FX_NATIVE_VOID(AddAnimOb, 156, (struct AnimOb *ob, struct AnimOb **key, struct RastPort *rp),
               (void)ob; (void)key; (void)rp)
FX_NATIVE_VOID(Animate, 162, (struct AnimOb **key, struct RastPort *rp), (void)key; (void)rp)
FX_NATIVE_VOID(InitGMasks, 174, (struct AnimOb *ob), (void)ob)
FX_NATIVE_VOID(FreeGBuffers, fx_last_vector, (struct AnimOb *ob, struct RastPort *rp, BOOL db),
               (void)ob; (void)rp; (void)db)

static BOOL fx_GetGBuffers(struct AnimOb *ob, struct RastPort *rp, BOOL db)
{
    (void)ob;
    (void)rp;
    (void)db;
    ++fx_native_calls[fx_get_gbuffers];
    return TRUE;
}

#define AddBob fx_AddBob
#define AddVSprite fx_AddVSprite
#define DoCollision fx_DoCollision
#define DrawGList fx_DrawGList
#define InitGels fx_InitGels
#define InitMasks fx_InitMasks
#define RemIBob fx_RemIBob
#define RemVSprite fx_RemVSprite
#define SetCollision fx_SetCollision
#define SortGList fx_SortGList
#define AddAnimOb fx_AddAnimOb
#define Animate fx_Animate
#define GetGBuffers fx_GetGBuffers
#define InitGMasks fx_InitGMasks
#define FreeGBuffers fx_FreeGBuffers
#include "gels_thunks.inc"

static IPTR fx_call(unsigned lvo, struct fx_cpu *cpu)
{
    const struct fx_thunk_entry *tables[] = { fx_manual, fx_gen };
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i)
        for (const struct fx_thunk_entry *entry = tables[i]; entry->thunk; ++entry)
            if (entry->lvo == lvo)
                return entry->thunk(&fx_context, cpu);

    fprintf(stderr, "Missing graphics vector -%u\n", lvo);
    ++fx_failures;
    return 0;
}

static void fx_expect_memory(const char *scenario)
{
    for (unsigned i = 0; i < sizeof(fx_memory); ++i)
    {
        if (fx_memory[i] == fx_expected[i])
            continue;
        fprintf(stderr, "%s at 0x%x: expected %02x, got %02x\n", scenario, i,
                (unsigned)fx_expected[i], (unsigned)fx_memory[i]);
        ++fx_failures;
        return;
    }
}

static void fx_put_pointer(UBYTE *dest, ULONG value)
{
    dest[0] = (UBYTE)(value >> 24);
    dest[1] = (UBYTE)(value >> 16);
    dest[2] = (UBYTE)(value >> 8);
    dest[3] = (UBYTE)value;
}

static void fx_expect_init(const char *scenario, ULONG head, ULONG tail, ULONG info,
                           ULONG collision, BOOL clear_collision)
{
    struct fx_cpu cpu = { { head, tail, info }, { 0 } };
    const UBYTE head_fields[] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x80, 0, 0x80, 0, 0xa5, 0xa5, 0x80, 0, 0x80, 0,
    };
    const UBYTE tail_fields[] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xa5, 0xa5, 0xa5, 0xa5,
        0x7f, 0xff, 0x7f, 0xff, 0xa5, 0xa5, 0x7f, 0xff, 0x7f, 0xff,
    };

    memset(fx_memory, 0xa5, sizeof(fx_memory));
    fx_put_pointer(fx_memory + info + 18, collision);
    memcpy(fx_expected, fx_memory, sizeof(fx_expected));
    memcpy(fx_expected + head, head_fields, sizeof(head_fields));
    memcpy(fx_expected + tail, tail_fields, sizeof(tail_fields));
    fx_put_pointer(fx_expected + head, tail);
    fx_put_pointer(fx_expected + head + 12, tail);
    fx_put_pointer(fx_expected + tail + 4, head);
    fx_put_pointer(fx_expected + info + 2, head);
    fx_put_pointer(fx_expected + info + 6, tail);
    if (clear_collision)
        memset(fx_expected + collision, 0, 4);

    fx_call(fx_init_gels, &cpu);
    fx_expect_memory(scenario);
}

static void fx_invalid_init(void)
{
    const struct { const char *scenario; ULONG head, tail, info; } cases[] = {
        { "null head", 0, fx_tail, fx_info },
        { "null tail", fx_head, 0, fx_info },
        { "null GelsInfo", fx_head, fx_tail, 0 },
        { "odd head", fx_head + 1, fx_tail, fx_info },
        { "odd tail", fx_head, fx_tail + 1, fx_info },
        { "odd GelsInfo", fx_head, fx_tail, fx_info + 1 },
        { "head beyond memory", UINT32_MAX - 1, fx_tail, fx_info },
        { "tail at memory end", fx_head, fx_memory_size, fx_info },
        { "GelsInfo at memory end", fx_head, fx_tail, fx_memory_size },
        { "short head span", fx_memory_size - fx_vsprite_size + 2, fx_tail, fx_info },
        { "short tail span", fx_head, fx_memory_size - fx_vsprite_size + 2, fx_info },
        { "short GelsInfo span", fx_head, fx_tail, fx_memory_size - fx_gelsinfo_size + 2 },
        { "coincident sentinels", fx_head, fx_head, fx_info },
        { "overlapping sentinels", fx_head + fx_vsprite_size - 2, fx_head, fx_info },
        { "head overlapping GelsInfo", fx_head, fx_tail, fx_head + fx_vsprite_size - 2 },
        { "GelsInfo overlapping tail", fx_head, fx_tail, fx_tail - fx_gelsinfo_size + 2 },
        { "protected head", 0x3fe, fx_tail, fx_info },
        { "protected tail", fx_head, 0x3fe, fx_info },
        { "protected GelsInfo", fx_head, fx_tail, 0x3fe },
    };

    memset(fx_memory, 0xa5, sizeof(fx_memory));
    fx_put_pointer(fx_memory + fx_info + 18, 0x602);
    memcpy(fx_expected, fx_memory, sizeof(fx_expected));
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        struct fx_cpu cpu = { { cases[i].head, cases[i].tail, cases[i].info }, { 0 } };
        fx_call(fx_init_gels, &cpu);
        fx_expect_memory(cases[i].scenario);
        memcpy(fx_memory, fx_expected, sizeof(fx_memory));
    }
}

int main(void)
{
    fx_expect_init("separate spans and collision table", fx_head, fx_tail, fx_info, 0x602, TRUE);
    fx_expect_init("collision entry ending at memory end", fx_head, fx_tail, fx_info,
                   fx_memory_size - 4, TRUE);
    fx_expect_init("null collision table", fx_head, fx_tail, fx_info, 0, FALSE);
    fx_expect_init("odd collision table", fx_head, fx_tail, fx_info, 0x601, FALSE);
    fx_expect_init("protected collision table", fx_head, fx_tail, fx_info, 0x3fc, FALSE);
    fx_expect_init("collision table beyond memory", fx_head, fx_tail, fx_info, UINT32_MAX - 1, FALSE);
    fx_expect_init("short collision entry", fx_head, fx_tail, fx_info, fx_memory_size - 2, FALSE);
    fx_expect_init("adjacent spans ending at memory end", fx_memory_size - fx_vsprite_size,
                   fx_memory_size - 2 * fx_vsprite_size,
                   fx_memory_size - 2 * fx_vsprite_size - fx_gelsinfo_size, 0, FALSE);
    fx_invalid_init();

    for (unsigned i = 0; i < sizeof(fx_vectors) / sizeof(fx_vectors[0]); ++i)
    {
        unsigned lvo = fx_vectors[i];
        if (lvo != fx_init_gels)
        {
            char scenario[48];
            struct fx_cpu cpu = { { fx_head, fx_tail, fx_info }, { 1 } };
            IPTR result = fx_call(lvo, &cpu);
            if (lvo == fx_get_gbuffers && result != FALSE)
            {
                fprintf(stderr, "GetGBuffers returned nonzero\n");
                ++fx_failures;
            }
            snprintf(scenario, sizeof(scenario), "program memory after graphics vector -%u", lvo);
            fx_expect_memory(scenario);
            memcpy(fx_memory, fx_expected, sizeof(fx_memory));
        }
        if (fx_native_calls[lvo])
        {
            fprintf(stderr, "Graphics vector -%u called native graphics %u time(s)\n",
                    lvo, fx_native_calls[lvo]);
            ++fx_failures;
        }
    }

    if (fx_failures)
    {
        printf("GELS checks failed: %u\n", fx_failures);
        return 1;
    }
    puts("GELS checks passed");
    return 0;
}
