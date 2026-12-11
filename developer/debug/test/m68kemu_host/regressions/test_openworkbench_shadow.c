/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 *
 * Behavioural regression test for OpenWorkBench() returning a 68k Screen
 * shadow rather than a raw native pointer.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t   UBYTE;
typedef uint16_t  UWORD;
typedef uint32_t  ULONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void     *APTR;

#include "constants.inc"

struct Screen {
    UWORD Width;
    UWORD Height;
    UWORD BarHeight;
};

struct M68KShadowEntry {
    ULONG m68k_addr;
    void *native_ptr;
    UWORD type;
};

struct M68KEmuContext {
    UBYTE *mem;
    ULONG  mem_size;
    ULONG  heap_next;
    UWORD  num_shadows;
    struct M68KShadowEntry shadow_map[M68KEMU_MAX_SHADOWS];
    BPTR  *handles;
    ULONG  num_handles;
};

struct FakeCPU {
    ULONG d[8];
    ULONG a[8];
};

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    ctx->mem[addr] = (UBYTE)(val >> 8);
    ctx->mem[addr + 1] = (UBYTE)(val & 0xFF);
}

static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    return (UWORD)(((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1]);
}

#include "helpers.inc"

static char g_last_shadow_name[32];
static void *g_last_shadow_native = NULL;

static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *name, void *native)
{
    snprintf(g_last_shadow_name, sizeof(g_last_shadow_name), "%s", name);
    g_last_shadow_native = native;

    for (UWORD i = 0; i < ctx->num_shadows; i++) {
        if (ctx->shadow_map[i].native_ptr == native && ctx->shadow_map[i].type == 1)
            return ctx->shadow_map[i].m68k_addr;
    }

    ULONG m = ctx->heap_next;
    ctx->heap_next += 64;
    if (ctx->num_shadows >= M68KEMU_MAX_SHADOWS || ctx->heap_next > ctx->mem_size)
        return 0;

    ctx->shadow_map[ctx->num_shadows].m68k_addr = m;
    ctx->shadow_map[ctx->num_shadows].native_ptr = native;
    ctx->shadow_map[ctx->num_shadows].type = 1;
    ctx->num_shadows++;

    if ((uintptr_t)native != (uintptr_t)0x0000001234567890ULL) {
        struct Screen *s = (struct Screen *)native;
        m68k_write16(ctx, m + 12, s->Width);
        m68k_write16(ctx, m + 14, s->Height);
        ctx->mem[m + 30] = (UBYTE)s->BarHeight;
    }
    return m;
}

static IPTR g_wb_ret = 0;
static IPTR OpenWorkBench(void) { return g_wb_ret; }

#include "thunk.inc"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        g_failures++; \
    } \
} while (0)

int main(void)
{
    static UBYTE mem[65536];
    struct M68KEmuContext ctx;
    struct FakeCPU cpu;
    struct Screen wb = { 1024, 768, 17 };

    memset(&ctx, 0, sizeof(ctx));
    memset(&cpu, 0, sizeof(cpu));
    memset(mem, 0, sizeof(mem));
    ctx.mem = mem;
    ctx.mem_size = sizeof(mem);
    ctx.heap_next = 0x1000;

    /* 1. Native Workbench Screen pointer becomes a 68k Screen shadow */
    g_wb_ret = (IPTR)&wb;
    IPTR r1 = thunk_intuition_OpenWorkBench(&ctx, &cpu);
    CHECK(r1 > 0 && r1 < ctx.mem_size && r1 < M68KEMU_HANDLE_BASE,
          "OpenWorkBench(wb): returns 68k address inside containment memory");
    CHECK(strcmp(g_last_shadow_name, "Screen") == 0 && g_last_shadow_native == &wb,
          "OpenWorkBench(wb): calls shadow_create_by_name(ctx, \"Screen\", wb)");
    CHECK(m68k_to_host_or_shadow(&ctx, (ULONG)r1) == &wb,
          "OpenWorkBench(wb): shadow resolves back to exact native Screen");
    if (r1 > 0 && r1 + 32 < ctx.mem_size) {
        CHECK(m68k_read16(&ctx, (ULONG)r1 + 12) == 1024, "OpenWorkBench(wb): Width == 1024");
        CHECK(m68k_read16(&ctx, (ULONG)r1 + 14) == 768,  "OpenWorkBench(wb): Height == 768");
        CHECK(ctx.mem[r1 + 30] == 17, "OpenWorkBench(wb): BarHeight == 17");
    }

    /* 2. Repeated call reuses the same Screen shadow */
    IPTR r2 = thunk_intuition_OpenWorkBench(&ctx, &cpu);
    CHECK(r2 == r1 && r1 != 0, "OpenWorkBench(wb): second call reuses same Screen shadow");

    /* 3. High >4GB native Screen pointer never truncates raw into D0 */
    void *high_scr = (void *)(uintptr_t)0x0000001234567890ULL;
    g_wb_ret = (IPTR)high_scr;
    IPTR r3 = thunk_intuition_OpenWorkBench(&ctx, &cpu);
    CHECK(r3 > 0 && r3 < ctx.mem_size && r3 < M68KEMU_HANDLE_BASE,
          "OpenWorkBench(>4GB): returns 68k shadow address, not raw truncated pointer");
    CHECK(strcmp(g_last_shadow_name, "Screen") == 0 && g_last_shadow_native == high_scr,
          "OpenWorkBench(>4GB): calls shadow_create_by_name with high native pointer");
    CHECK(m68k_to_host_or_shadow(&ctx, (ULONG)r3) == high_scr,
          "OpenWorkBench(>4GB): shadow resolves back to high native pointer");

    /* 4. NULL return passes 0 cleanly without creating a shadow */
    g_last_shadow_name[0] = '\0';
    g_wb_ret = 0;
    CHECK(thunk_intuition_OpenWorkBench(&ctx, &cpu) == 0, "OpenWorkBench(NULL) -> 0");
    CHECK(g_last_shadow_name[0] == '\0', "OpenWorkBench(NULL) does not call shadow_create_by_name");

    printf("test_openworkbench_shadow: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
