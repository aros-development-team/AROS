/* Copyright (C) 2026, The AROS Development Team. All rights reserved.

   Guest Exec heap alignment through the production allocation thunks. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define bug(...) ((void)0)

#include "constants.inc"
#include "heap_constants.inc"

struct M68KHeapRegion { ULONG start, end, free, avail, mh; };
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, heap_start, heap_end;
    struct M68KHeapRegion rgn[2];
    BOOL low_guard, trace_calls;
    unsigned num_gobjs;
    unsigned num_own_rps;
    unsigned num_port_twins;
};
struct Regs { ULONG d[2], a[2]; };
#define THUNK_D(n) (((struct Regs *)cpu)->d[n])
#define THUNK_A(n) (((struct Regs *)cpu)->a[n])

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)ctx;
    (void)addr;
    (void)who;
}

static void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}

static void m68k_own_rps_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}

static void m68k_port_twins_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}

static void m68k_heap_track_add(struct M68KEmuContext *ctx, ULONG blk, ULONG addr, ULONG size)
{
    (void)ctx;
    (void)blk;
    (void)addr;
    (void)size;
}

static void m68k_heap_track_del(struct M68KEmuContext *ctx, ULONG blk)
{
    (void)ctx;
    (void)blk;
}

static void imsg_copy_freed(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    (void)addr;
}

#include "accessors.inc"
#include "memheader.inc"
#include "heap.inc"

#define CHIP_START 0x1000u
#define CHIP_BYTES 0x8000u
#define FAST_BYTES 0x8000u

static UBYTE arena[M68KEMU_CHIP_END + FAST_BYTES];
static struct M68KEmuContext ctx;
static unsigned checks, failures;

static void check(BOOL condition, const char *label)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        printf("FAIL: %s\n", label);
    }
}

static void region(int index, ULONG start, ULONG bytes, ULONG mh)
{
    ctx.rgn[index] = (struct M68KHeapRegion){start, start + bytes, start, bytes, mh};
    m68k_write32(&ctx, start + FB_NEXT, 0);
    m68k_write32(&ctx, start + FB_SIZE, bytes);
    heap_publish(&ctx, &ctx.rgn[index]);
}

static void reset(void)
{
    memset(arena, 0xa5, sizeof(arena));
    ctx = (struct M68KEmuContext){.mem = arena, .mem_size = sizeof(arena),
        .heap_start = CHIP_START, .heap_end = sizeof(arena)};
    region(RGN_CHIP, CHIP_START, CHIP_BYTES, 0x400);
    region(RGN_FAST, M68KEMU_CHIP_END, FAST_BYTES, 0x440);
}

static ULONG exec_call(IPTR (*thunk)(struct M68KEmuContext *, void *),
                      ULONG d0, ULONG d1, ULONG a0, ULONG a1)
{
    struct Regs regs = {{d0, d1}, {a0, a1}};
    return (ULONG)thunk(&ctx, &regs);
}

static ULONG available(ULONG flags)
{
    return exec_call(thunk_exec_AvailMem, 0, flags, 0, 0);
}

static void private_pool_in_allocmem(void)
{
    const ULONG bytes = 0x4000;
    ULONG first, mh, chunk, block;

    reset();
    first = exec_call(thunk_exec_AllocMem, 4, MEMF_FAST, 0, 0);
    mh = exec_call(thunk_exec_AllocMem, bytes, MEMF_FAST | MEMF_CLEAR, 0, 0);
    check(first && !(first & 7), "four-byte AllocMem payload is eight-byte aligned");
    check(mh && !(mh & 7), "AllocMem backing a private MemHeader is eight-byte aligned");
    if (!first || !mh)
        return;

    chunk = mh + M68K_SIZEOF_MEMHEADER;
    m68k_write32(&ctx, mh + M68K_MH_FIRST, chunk);
    m68k_write32(&ctx, mh + M68K_MH_FREE, bytes - M68K_SIZEOF_MEMHEADER);
    m68k_write32(&ctx, chunk + FB_NEXT, 0);
    m68k_write32(&ctx, chunk + FB_SIZE, bytes - M68K_SIZEOF_MEMHEADER);
    block = exec_call(thunk_exec_Allocate_m, 16, 0, mh, 0);
    check(block == chunk && m68k_read32(&ctx, mh + M68K_MH_FIRST) == chunk + 16,
          "Allocate splits the chunk in the AllocMem-backed MemHeader");
    if (block)
        exec_call(thunk_exec_Deallocate_m, 16, 0, mh, block);
    check(m68k_read32(&ctx, mh + M68K_MH_FIRST) == chunk &&
          m68k_read32(&ctx, mh + M68K_MH_FREE) == bytes - M68K_SIZEOF_MEMHEADER,
          "private pool accounting is restored");
    exec_call(thunk_exec_FreeMem, bytes, 0, 0, mh);
    exec_call(thunk_exec_FreeMem, 4, 0, 0, first);
    check(available(MEMF_FAST) == FAST_BYTES, "FreeMem restores Fast RAM accounting");
}

static void vec_and_pooled(void)
{
    ULONG vec, pool, p, q;

    reset();
    vec = exec_call(thunk_exec_AllocVec, 4, MEMF_CHIP | MEMF_CLEAR, 0, 0);
    pool = exec_call(thunk_exec_CreatePool, MEMF_CHIP, 0, 0, 0);
    p = exec_call(thunk_exec_AllocPooled, 4, 0, pool, 0);
    q = exec_call(thunk_exec_AllocPooled, 7, 0, pool, 0);
    check(vec && !(vec & 7) && !m68k_read32(&ctx, vec),
          "AllocVec returns an aligned and cleared payload");
    check(p && q && !((p | q) & 7), "AllocPooled returns aligned payloads");
    exec_call(thunk_exec_FreePooled, 4, 0, pool, p);
    exec_call(thunk_exec_FreeVec, 0, 0, 0, vec);
    exec_call(thunk_exec_DeletePool, 0, 0, pool, 0);
    check(available(MEMF_CHIP) == CHIP_BYTES &&
          available(MEMF_CHIP | MEMF_LARGEST) == CHIP_BYTES - M68KEMU_HEAP_HDR,
          "FreePooled, FreeVec and DeletePool restore one Chip RAM chunk");
}

static void absolute_allocation(void)
{
    const ULONG addr = CHIP_START + 21;
    const ULONG bytes = 9;
    ULONG mh, result;

    reset();
    mh = ctx.rgn[RGN_CHIP].mh;
    result = exec_call(thunk_exec_AllocAbs_m, bytes, 0, 0, addr);
    check(result == addr, "AllocAbs returns the exact requested address");
    check(available(MEMF_CHIP) == CHIP_BYTES - 24 &&
          available(MEMF_CHIP | MEMF_LARGEST) == CHIP_BYTES - 32 - M68KEMU_HEAP_HDR &&
          available(MEMF_CHIP | MEMF_TOTAL) == CHIP_BYTES,
          "AvailMem accounts for the padded absolute allocation");
    check(m68k_read32(&ctx, mh + M68K_MH_FIRST) == CHIP_START &&
          m68k_read32(&ctx, mh + M68K_MH_FREE) == CHIP_BYTES - 24 &&
          m68k_read32(&ctx, CHIP_START + FB_SIZE) == 8 &&
          m68k_read32(&ctx, CHIP_START + FB_NEXT) == CHIP_START + 32,
          "AllocAbs publishes both aligned fragments including the leading MemChunk");
    exec_call(thunk_exec_FreeMem, bytes, 0, 0, result);
    check(available(MEMF_CHIP) == CHIP_BYTES &&
          m68k_read32(&ctx, mh + M68K_MH_FREE) == CHIP_BYTES &&
          m68k_read32(&ctx, CHIP_START + FB_SIZE) == CHIP_BYTES &&
          !m68k_read32(&ctx, CHIP_START + FB_NEXT),
          "FreeMem finds the absolute block header and coalesces both fragments");
}

int main(void)
{
    private_pool_in_allocmem();
    vec_and_pooled();
    absolute_allocation();
    printf("guest heap alignment: %u/%u checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
