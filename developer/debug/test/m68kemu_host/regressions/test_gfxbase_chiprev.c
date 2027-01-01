/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef const char *CONST_STRPTR;

#include "declarations.inc"

struct M68KEmuContext {
    UBYTE *mem;
    UWORD num_libs, num_shadows;
    struct M68KFakeLibBase libs[M68KEMU_MAX_LIBS];
    struct {
        void *native_ptr; UWORD type;
        UBYTE saved_addr_only; ULONG m68k_addr;
    } shadow_map[1];
};
struct Library { UWORD lib_Version, lib_Revision; };
struct GfxBase { struct Library lib; UBYTE ChipRevBits0, MemType; };
static struct GfxBase gfx_native;
static unsigned native_calls;
static const struct { const char *name; } m68kemu_math_libs[] = {{ NULL }};
static const ULONG m68kemu_math_libs_count;
static const struct M68KStructLayout gfx_layout;
#define shadow_find_layout(label) (strcmp(label, gfx_layout.name) == 0 ? &gfx_layout : NULL)
#define OpenLibrary(name, version) (&gfx_native.lib)
static void CloseLibrary(struct Library *lib) {}
static void m68k_engine_invalidate(struct M68KEmuContext *ctx) {}
static void m68k_publish_base(struct M68KEmuContext *ctx, ULONG addr, const char *name) {}
static void m68k_publish_screens(struct M68KEmuContext *ctx, ULONG addr, void *lib) {}
static void m68k_publish_gfxbase(struct M68KEmuContext *ctx, ULONG addr, void *lib) {}
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags) { return 0; }
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *ptr, UWORD type) { return addr; }
static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG value) {}
static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD value)
{
    ctx->mem[addr] = value >> 8;
    ctx->mem[addr + 1] = value;
}

ULONG M68KEmu_GetD(void *cpu, unsigned reg) { return ((ULONG *)cpu)[reg]; }
ULONG SetChipRev(ULONG requested)
{
    native_calls++;
    return gfx_native.ChipRevBits0;
}

#include "definitions.inc"

static unsigned check_copy(UBYTE initial, UBYTE next)
{
    UBYTE memory[M68KEMU_LIBBASE_REGION + M68KEMU_LIBBASE_SIZE] = { 0 };
    struct M68KEmuContext ctx = { .mem = memory };
    ULONG requests[] = { 0, SETCHIPREV_ECS, SETCHIPREV_BEST };
    unsigned failed = 0;
    gfx_native.ChipRevBits0 = initial;
    ULONG base = M68KEmu_SetupLibBase(&ctx, 1, "graphics.library", 888 / M68K_JT_SLOT_SIZE,
                                     NULL, 0, NULL, 0);
    if (!base)
        return 1;
    UBYTE *guest = memory + base;
    failed += guest[236] != (initial | GFXF_BIG_BLITS);
    gfx_native.ChipRevBits0 = next;
    gfx_native.MemType = 0x40;
    shadow_sync(&ctx, &gfx_layout, base, &gfx_native);
    failed += guest[236] != (next | GFXF_BIG_BLITS);
    failed += gfx_native.ChipRevBits0 != next;
    failed += guest[237] != 0x40;

    /* A native change before the next sync must not affect the thunk. */
    UBYTE snapshot[gfx_layout.m68k_size];
    gfx_native.ChipRevBits0 = next ^ GFXF_HR_DENISE;
    memcpy(snapshot, guest, sizeof(snapshot));
    for (unsigned i = 0; i < sizeof(requests) / sizeof(requests[0]); i++)
        failed += CALL_SETCHIPREV(&ctx, &requests[i]) != snapshot[236];
    failed += memcmp(snapshot, guest, sizeof(snapshot)) != 0;
    ctx.num_libs = 0;
    failed += CALL_SETCHIPREV(&ctx, &requests[0]) != 0;
    return failed;
}

int main(void)
{
    const UBYTE other_bits = GFXF_HR_DENISE | GFXF_AA_MLISA;
    unsigned failed = check_copy(0, other_bits);
    failed += check_copy(other_bits, 0);
    failed += native_calls != 0;
    printf("GfxBase chip revision: %u checks failed\n", failed);
    return failed != 0;
}
