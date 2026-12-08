/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Version and revision in the 68k library header created by SetupLibBase.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef const char *CONST_STRPTR;
#define NT_LIBRARY 9
#include "constants.inc"
#include "math_names.inc"

struct Library { UWORD lib_Version, lib_Revision; };
struct M68KStructLayout { UWORD m68k_size, shadow_type; };
struct M68KThunkEntry;

struct FakeLibBase
{
    ULONG m68k_addr, pos_size, jt_start;
    UWORD lib_id, num_vectors;
    const struct M68KThunkEntry *thunks, *gen_thunks;
    ULONG num_thunks, num_gen_thunks;
    char name[64];
};

struct M68KEmuContext
{
    unsigned char mem[M68KEMU_LIBBASE_REGION + M68KEMU_LIBBASE_SIZE];
    UWORD num_libs;
    struct FakeLibBase libs[M68KEMU_MAX_LIBS];
};

static struct Library available = { 45, 7 };
static const char *native_name;

static struct Library *OpenLibrary(CONST_STRPTR name, ULONG version)
{
    if (version)
        abort();
    return native_name && !strcmp(name, native_name) ? &available : NULL;
}

static void CloseLibrary(struct Library *lib)
{
    if (lib != &available)
        abort();
}

/* These names never use a native base layout. */
static const struct M68KStructLayout *shadow_find_layout(const char *layout)
{
    (void)layout;
    abort();
}
static void shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *native, UWORD type)
{
    (void)ctx; (void)addr; (void)native; (void)type;
    abort();
}
static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                        ULONG addr, void *native)
{
    (void)ctx; (void)layout; (void)addr; (void)native;
    abort();
}
static void m68k_publish_screens(struct M68KEmuContext *ctx, ULONG addr, struct Library *native)
{
    (void)ctx; (void)addr; (void)native;
    abort();
}
static void m68k_publish_gfxbase(struct M68KEmuContext *ctx, ULONG addr, struct Library *native)
{
    (void)ctx; (void)addr; (void)native;
    abort();
}
static void m68k_publish_base(struct M68KEmuContext *ctx, ULONG addr, const char *name)
{
    (void)ctx; (void)addr; (void)name;
}
static void m68k_engine_invalidate(struct M68KEmuContext *ctx) { (void)ctx; }

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD value)
{
    if (addr >= sizeof(ctx->mem) - 1)
        abort();
    ctx->mem[addr] = value >> 8;
    ctx->mem[addr + 1] = value;
}

#include "setup.inc"

static unsigned failures;

static void check_version(struct M68KEmuContext *ctx, const char *name,
                          UWORD version, UWORD revision)
{
    ULONG base = M68KEmu_SetupLibBase(ctx, ctx->num_libs + 1, name, 6, NULL, 0, NULL, 0);
    ULONG ver = base + M68K_LIB_VERSION;
    ULONG rev = base + M68K_LIB_REVISION;

    if (!base || ((ctx->mem[ver] << 8) | ctx->mem[ver + 1]) != version ||
        ((ctx->mem[rev] << 8) | ctx->mem[rev + 1]) != revision)
    {
        fprintf(stderr, "%s: expected library version %u.%u\n", name,
                (unsigned)version, (unsigned)revision);
        ++failures;
    }
}

int main(void)
{
    struct M68KEmuContext ctx = {0};
    const char *names[] = {
        "mathffp.library", "mathtrans.library", "mathieeesingbas.library",
        "mathieeesingtrans.library", "mathieeedoubbas.library", "mathieeedoubtrans.library"
    };

    if (m68kemu_math_libs_count != sizeof(names) / sizeof(names[0]))
        abort();
    for (unsigned i = 0; i < m68kemu_math_libs_count; ++i)
    {
        if (strcmp(names[i], m68kemu_math_libs[i].name))
            abort();
        check_version(&ctx, names[i], 40, 0);
    }

    native_name = "mathieeesingbas.library";
    check_version(&ctx, native_name, 45, 7);
    check_version(&ctx, "example.library", 0, 0);
    if (!failures)
        puts("math library versions: 8 cases passed");
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
