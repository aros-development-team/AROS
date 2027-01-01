/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kemu.library — full containment memory model
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/notify.h>
#include <dos/dosasl.h>
#include <dos/bptr.h>
#include <dos/doshunks.h>
#include <dos/dostags.h>
#include <utility/tagitem.h>
#include <aros/macros.h>
#include <aros/debug.h>
#include <string.h>
#include <stdio.h>

#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"
#include "m68kemu_shadow.h"
extern ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);

struct M68KEmuContext *M68KEmu_CreateContextWithStack(struct M68KEmuLibBase *base,
                                                  ULONG requested_stack)
{
    UBYTE *mem;
    struct M68KEmuContext *ctx;
    ULONG heap_size;
    ULONG stack_size = requested_stack;

    /* Reserve the root stack before loading code or allocating from the
       heap. Keep the historical minimum, and leave the ROM and at least
       one free chunk below the stack. Validate before rounding or taking
       any native allocation. Keep the heap end aligned to MEM_BLOCKSIZE. */
    if (stack_size < M68KEMU_STACK_SIZE)
        stack_size = M68KEMU_STACK_SIZE;
    if (stack_size > M68KEMU_MEM_SIZE - M68KEMU_ROM_END - M68KEMU_HEAP_MIN_SPLIT)
        return NULL;
    stack_size = (stack_size + MEM_BLOCKMASK) & ~(ULONG)MEM_BLOCKMASK;

    mem = (UBYTE *)AllocMem(M68KEMU_MEM_SIZE, MEMF_CLEAR | MEMF_31BIT);
    if (!mem)
        return NULL;

    ctx = (struct M68KEmuContext *)AllocMem(sizeof(struct M68KEmuContext), MEMF_CLEAR);
    if (!ctx)
    {
        FreeMem(mem, M68KEMU_MEM_SIZE);
        return NULL;
    }
    m68k_gil_init(ctx);
    m68k_input_init(ctx);
    NEWLIST(&ctx->more_tasks);
    NEWLIST(&ctx->gfx_owned);
    ctx->emuBase = base;
    m68k_context_hold(ctx);         /* the caller's: released when its program has returned */

    ctx->mem      = mem;
    ctx->mem_size = M68KEMU_MEM_SIZE;
    /* programs size windows from the classic border widths; M68KEMU_CLASSICBORDERS=0 shows the real ones */
    {
        char v[4];
        ctx->classic_borders = !(GetVar((CONST_STRPTR)"M68KEMU_CLASSICBORDERS", (STRPTR)v, sizeof(v), 0) > 0 && v[0] == '0');
    }
    ctx->cacr     = CACRF_EnableI | CACRF_EnableD | CACRF_CopyBack;

    ctx->stack_top    = M68KEMU_MEM_SIZE;
    ctx->stack_bottom = M68KEMU_MEM_SIZE - stack_size;

    ctx->heap_start = M68KEMU_HEAP_BASE;
    ctx->heap_end   = ctx->stack_bottom;
    heap_size       = ctx->heap_end - ctx->heap_start;

    /* Two regions, as on an AGA machine: 2 MB of Chip RAM above the
       library bases, Fast RAM above that. The Fast region leaves out the
       CIA pages, the custom chip page and the Kickstart ROM at $F80000,
       which holds just the ROM header: programs read the Kickstart version
       and the ROM size from it. The CPU decodes the chip pages as registers,
       so they can never be handed out as memory. */
    ctx->rgn[RGN_CHIP].start = ctx->heap_start;
    ctx->rgn[RGN_CHIP].end   = M68KEMU_CHIP_END;
    ctx->rgn[RGN_CHIP].free  = ctx->heap_start;
    ctx->rgn[RGN_CHIP].avail = M68KEMU_CHIP_END - ctx->heap_start;
    m68k_write32(ctx, ctx->heap_start + FB_NEXT, 0);
    m68k_write32(ctx, ctx->heap_start + FB_SIZE, M68KEMU_CHIP_END - ctx->heap_start);

    ctx->rgn[RGN_FAST].start = M68KEMU_CHIP_END;
    ctx->rgn[RGN_FAST].end   = ctx->heap_end;
    ctx->rgn[RGN_FAST].free  = M68KEMU_CHIP_END;
    ctx->rgn[RGN_FAST].avail = heap_size - (M68KEMU_CHIP_END - ctx->heap_start) - M68KEMU_ROM_SIZE
                             - (M68KEMU_CIA_END - M68KEMU_CIA_BASE) - (M68KEMU_CUSTOM_END - M68KEMU_CUSTOM_BASE);
    m68k_write32(ctx, M68KEMU_CHIP_END + FB_NEXT, M68KEMU_CIA_END);
    m68k_write32(ctx, M68KEMU_CHIP_END + FB_SIZE, M68KEMU_CIA_BASE - M68KEMU_CHIP_END);
    m68k_write32(ctx, M68KEMU_CIA_END + FB_NEXT, M68KEMU_CUSTOM_END);
    m68k_write32(ctx, M68KEMU_CIA_END + FB_SIZE, M68KEMU_CUSTOM_BASE - M68KEMU_CIA_END);
    m68k_write32(ctx, M68KEMU_CUSTOM_END + FB_NEXT, M68KEMU_ROM_END);
    m68k_write32(ctx, M68KEMU_CUSTOM_END + FB_SIZE, M68KEMU_ROM_BASE - M68KEMU_CUSTOM_END);
    m68k_write32(ctx, M68KEMU_ROM_END + FB_NEXT, 0);
    m68k_write32(ctx, M68KEMU_ROM_END + FB_SIZE, ctx->heap_end - M68KEMU_ROM_END);

    m68k_write32(ctx, M68KEMU_ROM_BASE + 0, 0x11144ef9);
    m68k_write32(ctx, M68KEMU_ROM_BASE + 4, 0x00f80002);
    m68k_write32(ctx, M68KEMU_ROM_BASE + 8, 0x0000ffff);
    m68k_write16(ctx, M68KEMU_ROM_BASE + 12, SysBase->LibNode.lib_Version);
    m68k_write16(ctx, M68KEMU_ROM_BASE + 14, SysBase->LibNode.lib_Revision);
    m68k_write32(ctx, M68KEMU_ROM_END - 20, M68KEMU_ROM_SIZE);     /* ROM size, as at $FFFFEC */

    return ctx;
}

struct M68KEmuContext *M68KEmu_CreateContext(struct M68KEmuLibBase *base)
{
    return M68KEmu_CreateContextWithStack(base, 0);
}

static void m68k_library_table_done(struct M68KEmuContext *ctx)
{
    FreeVec(ctx->m68klibs);
    ctx->m68klibs = NULL;
    ctx->num_m68klibs = ctx->reserved_m68klibs = ctx->cap_m68klibs = 0;
}

static ULONG heap_alloc_hash(ULONG blk)
{
    blk ^= blk >> 16;
    blk *= 0x45D9F3Bu;
    blk ^= blk >> 16;
    return blk;
}

static BOOL heap_alloc_rehash(struct M68KEmuContext *ctx, ULONG new_cap)
{
    struct M68KHeapAlloc *tab;
    ULONG mask = new_cap - 1;

    if (!new_cap || (new_cap & mask) || new_cap > (ULONG)-1 / sizeof(*tab))
        return FALSE;
    tab = (struct M68KHeapAlloc *)AllocVec(new_cap * sizeof(*tab), MEMF_ANY | MEMF_CLEAR);
    if (!tab)
        return FALSE;
    if (ctx->heap_allocs)
    {
        for (ULONG i = 0; i < ctx->heap_alloc_cap; i++)
        {
            struct M68KHeapAlloc e = ctx->heap_allocs[i];
            ULONG idx;

            if (e.blk <= 1)
                continue;
            idx = heap_alloc_hash(e.blk) & mask;
            while (tab[idx].blk)
                idx = (idx + 1) & mask;
            tab[idx] = e;
        }
        FreeVec(ctx->heap_allocs);
    }
    ctx->heap_allocs = tab;
    ctx->heap_alloc_cap = new_cap;
    ctx->heap_alloc_used = ctx->heap_alloc_live;
    return TRUE;
}

static void m68k_heap_track_done(struct M68KEmuContext *ctx)
{
    FreeVec(ctx->heap_allocs);
    ctx->heap_allocs = NULL;
    ctx->heap_alloc_cap = ctx->heap_alloc_live = ctx->heap_alloc_used = 0;
}

void m68k_heap_track_add(struct M68KEmuContext *ctx, ULONG blk, ULONG addr, ULONG size)
{
    ULONG mask, idx, first_tomb;

    if (blk <= 1 || !addr)
        return;
    /* Rehash at 70% used (live + tombstones), growing capacity only when live
       entries exceed half the table so repeated alloc/free loops reclaim
       tombstones in place without growing host memory. */
    if (!ctx->heap_alloc_cap)
    {
        if (!heap_alloc_rehash(ctx, 256))
            return;
    }
    else if ((ctx->heap_alloc_used + 1) * 10 >= ctx->heap_alloc_cap * 7)
    {
        ULONG next_cap = (ctx->heap_alloc_live * 2 >= ctx->heap_alloc_cap)
                         ? ctx->heap_alloc_cap * 2 : ctx->heap_alloc_cap;
        if (next_cap < ctx->heap_alloc_cap || !heap_alloc_rehash(ctx, next_cap))
        {
            if (ctx->heap_alloc_live >= ctx->heap_alloc_cap)
                return;
        }
    }
    mask = ctx->heap_alloc_cap - 1;
    idx = heap_alloc_hash(blk) & mask;
    first_tomb = ctx->heap_alloc_cap;
    for (ULONG n = 0; n < ctx->heap_alloc_cap; n++)
    {
        struct M68KHeapAlloc *e = &ctx->heap_allocs[idx];
        if (e->blk == 0)
        {
            if (first_tomb < ctx->heap_alloc_cap)
                e = &ctx->heap_allocs[first_tomb];
            else
                ctx->heap_alloc_used++;
            e->blk = blk;
            e->addr = addr;
            e->size = size;
            ctx->heap_alloc_live++;
            return;
        }
        if (e->blk == 1)
        {
            if (first_tomb == ctx->heap_alloc_cap)
                first_tomb = idx;
        }
        else if (e->blk == blk)
        {
            e->addr = addr;
            e->size = size;
            return;
        }
        idx = (idx + 1) & mask;
    }
    if (first_tomb < ctx->heap_alloc_cap)
    {
        ctx->heap_allocs[first_tomb].blk = blk;
        ctx->heap_allocs[first_tomb].addr = addr;
        ctx->heap_allocs[first_tomb].size = size;
        ctx->heap_alloc_live++;
    }
}

void m68k_heap_track_del(struct M68KEmuContext *ctx, ULONG blk)
{
    ULONG mask, idx;

    if (blk <= 1 || !ctx->heap_allocs || !ctx->heap_alloc_cap)
        return;
    mask = ctx->heap_alloc_cap - 1;
    idx = heap_alloc_hash(blk) & mask;
    for (ULONG n = 0; n < ctx->heap_alloc_cap; n++)
    {
        struct M68KHeapAlloc *e = &ctx->heap_allocs[idx];
        if (e->blk == 0)
            return;
        if (e->blk == blk)
        {
            e->blk = 1;
            e->addr = 0;
            e->size = 0;
            if (ctx->heap_alloc_live)
                ctx->heap_alloc_live--;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

BOOL M68KEmu_HeapIsExact(const struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    ULONG blk, mask, idx;

    if (!ctx || !ctx->heap_allocs || !ctx->heap_alloc_cap || !size ||
        addr < ctx->heap_start + M68KEMU_HEAP_HDR || addr >= ctx->heap_end)
        return FALSE;
    blk = (addr - M68KEMU_HEAP_HDR) & ~(ULONG)MEM_BLOCKMASK;
    if (blk <= 1)
        return FALSE;
    mask = ctx->heap_alloc_cap - 1;
    idx = heap_alloc_hash(blk) & mask;
    for (ULONG n = 0; n < ctx->heap_alloc_cap; n++)
    {
        const struct M68KHeapAlloc *e = &ctx->heap_allocs[idx];
        if (e->blk == 0)
            return FALSE;
        if (e->blk == blk)
            return e->addr == addr && e->size == size;
        idx = (idx + 1) & mask;
    }
    return FALSE;
}

BOOL M68KEmu_HeapFreeExact(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    if (!M68KEmu_HeapIsExact(ctx, addr, size))
        return FALSE;
    M68KEmu_HeapFree(ctx, addr, size);
    return TRUE;
}

void M68KEmu_DestroyContext(struct M68KEmuContext *ctx)
{
    if (!ctx) return;
    m68k_input_cleanup(ctx);
    m68k_audio_cleanup(ctx);
    m68k_devices_cleanup(ctx);
    m68k_chipset_close(ctx);
    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        M68KEmu_FreeNestCpus(ctx, &ctx->tasks[i]);
    while (!IsMinListEmpty(&ctx->more_tasks))
    {
        struct M68KTaskState *ts = (struct M68KTaskState *)RemHead((struct List *)&ctx->more_tasks);
        M68KEmu_FreeNestCpus(ctx, ts);
        FreeMem(ts, sizeof(*ts));
    }
    M68KEmu_FreeNestCpus(ctx, &ctx->orphan);
    /* the engine goes after the last CPU and before the program's memory */
    m68k_engine_close(ctx);
    /* system and ASL requesters and IFF handles the program left open,
       while shadows resolve */
    m68k_sysrequest_cleanup(ctx);
    m68k_asl_cleanup(ctx);
    m68k_iffparse_cleanup(ctx);
    /* visitor locks of a public screen list the program did not unlock */
    m68k_pubscreen_list_release(ctx);
    /* notifications the program left running would signal a port that is gone */
    for (UWORD i = 0; i < ctx->num_notify; i++)
    {
        EndNotify(ctx->notify[i].nr);
        FreeVec(ctx->notify[i].nr->nr_Name);
        FreeVec(ctx->notify[i].nr);
    }
    ctx->num_notify = 0;
    m68k_port_twins_cleanup(ctx);
    for (int i = 0; i < 16; i++)
        if (ctx->fibs[i].native)
            FreeDosObject(DOS_FIB, ctx->fibs[i].native);
    /* pattern matches the program did not end hold directory locks */
    for (int i = 0; i < 16; i++)
        if (ctx->anchors[i].native)
        {
            MatchEnd(ctx->anchors[i].native);
            FreeVec(ctx->anchors[i].native);
            ctx->anchors[i].native = NULL;
        }
    m68k_pens_cleanup(ctx);
    /* Only the mapping records are context-owned. DOS manages stream
       ownership independently and the entire guest heap is released below. */
    while (ctx->files)
    {
        struct M68KFileHandle *file = ctx->files;

        ctx->files = file->next;
        FreeVec(file);
    }
    while (ctx->files_closed)
    {
        struct M68KFileHandle *file = ctx->files_closed;

        ctx->files_closed = file->next;
        FreeVec(file);
    }
    if (ctx->handles) FreeVec(ctx->handles);
    m68k_boopsi_cleanup(ctx);
    m68k_bitmap_cleanup(ctx);
    while (!IsListEmpty(&ctx->gfx_owned))
    {
        struct Node *n = RemHead(&ctx->gfx_owned);
        if (n->ln_Type)
            FreeVec(*(APTR *)(n + 1));
        FreeVec(n);
    }
    m68k_own_rps_cleanup(ctx);
    m68k_gfxbase_cleanup(ctx);
    M68KEmu_SegListsDone(ctx);         /* the records of the copies the program still holds */
    m68k_library_table_done(ctx);
    m68k_heap_track_done(ctx);
    /* an engine that kept its domain still points into the memory and the map */
    if (ctx->eng_kept)
        return;
    /* A device that ignored abort can still use a buffer in the arena. */
    if (ctx->mem && !m68k_devices_busy(ctx)) FreeMem(ctx->mem, ctx->mem_size);
    FreeMem(ctx, sizeof(struct M68KEmuContext));
}

/* Each region's 68k MemHeader (see shadow_init_execbase) follows its free
   list: the first chunk and the free byte count */
static void heap_publish(struct M68KEmuContext *ctx, struct M68KHeapRegion *r)
{
    if (r->mh)
    {
        m68k_write32(ctx, r->mh + M68K_MH_FIRST, r->free);
        m68k_write32(ctx, r->mh + M68K_MH_FREE, r->avail);
    }
}

struct M68KHeapRegion *M68KEmu_HeapRegion(struct M68KEmuContext *ctx, ULONG addr)
{
    return &ctx->rgn[addr < M68KEMU_CHIP_END ? RGN_CHIP : RGN_FAST];
}

static ULONG heap_largest(struct M68KEmuContext *ctx, struct M68KHeapRegion *r)
{
    ULONG largest = 0, c, n = 0;

    for (c = r->free; c && n < 100000; c = m68k_read32(ctx, c + FB_NEXT), n++)
    {
        ULONG bs = m68k_read32(ctx, c + FB_SIZE);
        if (bs > largest) largest = bs;
    }
    return largest > M68KEMU_HEAP_HDR ? largest - M68KEMU_HEAP_HDR : 0;
}

/* AvailMem() for the regions requirements select */
ULONG M68KEmu_HeapAvail(struct M68KEmuContext *ctx, ULONG reqs)
{
    ULONG res = 0;
    int i;

    for (i = 0; i < 2; i++)
    {
        struct M68KHeapRegion *r = &ctx->rgn[i];
        ULONG v;

        if ((reqs & MEMF_CHIP) && i != RGN_CHIP) continue;
        if ((reqs & MEMF_FAST) && i != RGN_FAST) continue;
        if (reqs & MEMF_TOTAL)
            v = r->end - r->start - (i == RGN_FAST ? M68KEMU_ROM_SIZE : 0);
        else if (reqs & MEMF_LARGEST)
            v = heap_largest(ctx, r);
        else
            v = r->avail;
        if (reqs & MEMF_LARGEST)
            res = v > res ? v : res;
        else
            res += v;
    }
    return res;
}

/* AllocAbs(): the block at a fixed address, header included, if that range
   is free; 0 otherwise, as exec answers for memory that is taken or absent */
ULONG M68KEmu_HeapAllocAbs(struct M68KEmuContext *ctx, ULONG size, ULONG addr)
{
    struct M68KHeapRegion *r;
    ULONG blk, end, prev = 0, cur;

    if (!size || addr < ctx->heap_start + M68KEMU_HEAP_HDR || addr >= ctx->heap_end ||
        size > ctx->heap_end - addr)
        return 0;
    r = M68KEmu_HeapRegion(ctx, addr);
    blk = (addr - M68KEMU_HEAP_HDR) & ~(ULONG)MEM_BLOCKMASK;
    end = (addr + size + MEM_BLOCKMASK) & ~(ULONG)MEM_BLOCKMASK;

    for (cur = r->free; cur; prev = cur, cur = m68k_read32(ctx, cur + FB_NEXT))
    {
        ULONG csize = m68k_read32(ctx, cur + FB_SIZE), cend = cur + csize;
        ULONG next = m68k_read32(ctx, cur + FB_NEXT);

        if (blk < cur || end > cend)
            continue;
        /* the part after the block stays free, if big enough */
        if (cend - end >= M68KEMU_HEAP_MIN_SPLIT)
        {
            m68k_write32(ctx, end + FB_NEXT, next);
            m68k_write32(ctx, end + FB_SIZE, cend - end);
            next = end;
        }
        else
            end = cend;
        /* Even a single MemChunk before the block must stay free: HeapFree
           locates the header by rounding down from the requested address. */
        if (blk > cur)
        {
            m68k_write32(ctx, cur + FB_SIZE, blk - cur);
            m68k_write32(ctx, cur + FB_NEXT, next);
        }
        else
        {
            if (prev)
                m68k_write32(ctx, prev + FB_NEXT, next);
            else
                r->free = next;
        }
        m68k_write32(ctx, blk, end - blk);
        r->avail -= end - blk;
        heap_publish(ctx, r);
        m68k_heap_track_add(ctx, blk, addr, size);
        return addr;
    }
    return 0;
}

/* Free blocks are Amiga MemChunks (next, size), so a region's free list is
   its MemHeader's chunk list. The allocated block's eight-byte size header
   keeps the payload aligned for AllocMem(), AllocVec() and AllocPooled(). */
static ULONG heap_alloc_in(struct M68KEmuContext *ctx, struct M68KHeapRegion *r,
                           ULONG size, ULONG needed, ULONG requirements)
{
    ULONG prev = 0, cur = r->free;

    while (cur)
    {
        ULONG blk_size = m68k_read32(ctx, cur + FB_SIZE);
        ULONG blk_next = m68k_read32(ctx, cur + FB_NEXT);

        if (blk_size >= needed)
        {
            ULONG remainder = blk_size - needed;

            if (remainder >= M68KEMU_HEAP_MIN_SPLIT)
            {
                /* Split: keep remainder as free, allocate from end */
                m68k_write32(ctx, cur + FB_SIZE, remainder);
                m68k_write32(ctx, cur + remainder, needed);
                if (requirements & MEMF_CLEAR)
                    memset(ctx->mem + cur + remainder + M68KEMU_HEAP_HDR, 0, size);
                r->avail -= needed;
                heap_publish(ctx, r);
                return cur + remainder + M68KEMU_HEAP_HDR;
            }
            /* Use whole block */
            needed = blk_size;
            if (prev)
                m68k_write32(ctx, prev + FB_NEXT, blk_next);
            else
                r->free = blk_next;
            m68k_write32(ctx, cur, needed);
            if (requirements & MEMF_CLEAR)
                memset(ctx->mem + cur + M68KEMU_HEAP_HDR, 0, needed - M68KEMU_HEAP_HDR);
            r->avail -= needed;
            heap_publish(ctx, r);
            return cur + M68KEMU_HEAP_HDR;
        }
        prev = cur;
        cur  = blk_next;
    }
    return 0;
}

/* MEMF_CHIP comes from Chip RAM only, MEMF_FAST from Fast RAM only; other
   requests prefer Fast RAM, as exec's MemList order does */
ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG requirements)
{
    ULONG orig_size = size, needed, a;

    /* Round the guest size and add its header without wrapping ULONG. */
    if (size > (ULONG)-1 - M68KEMU_HEAP_HDR - MEM_BLOCKMASK)
        return 0;

    size   = (size + MEM_BLOCKMASK) & ~(ULONG)MEM_BLOCKMASK;
    needed = size + M68KEMU_HEAP_HDR;  /* header */

    if (!(requirements & MEMF_CHIP) &&
        (a = heap_alloc_in(ctx, &ctx->rgn[RGN_FAST], size, needed, requirements)))
    {
        m68k_heap_track_add(ctx, a - M68KEMU_HEAP_HDR, a, orig_size);
        return a;
    }
    if (!(requirements & MEMF_FAST) &&
        (a = heap_alloc_in(ctx, &ctx->rgn[RGN_CHIP], size, needed, requirements)))
    {
        m68k_heap_track_add(ctx, a - M68KEMU_HEAP_HDR, a, orig_size);
        return a;
    }
    if (ctx->trace_calls)
        bug("[m68kemu] HeapAlloc(%lu, %08lx) failed: chip %lu free (largest %lu), fast %lu free (largest %lu)\n",
        (unsigned long)size, (unsigned long)requirements,
        (unsigned long)ctx->rgn[RGN_CHIP].avail, (unsigned long)heap_largest(ctx, &ctx->rgn[RGN_CHIP]),
        (unsigned long)ctx->rgn[RGN_FAST].avail, (unsigned long)heap_largest(ctx, &ctx->rgn[RGN_FAST]));
    return 0;
}

void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    struct M68KHeapRegion *r;
    ULONG blk, blk_size, prev, cur;

    if (!addr) return;

    blk      = (addr - M68KEMU_HEAP_HDR) & ~(ULONG)MEM_BLOCKMASK;
    /* Only a block this heap handed out may come back: an address outside
       the heap, a size that runs past it, or a block already on the free
       list would wreck the list (the program's FreeMem() takes any pointer) */
    if (addr < ctx->heap_start + M68KEMU_HEAP_HDR || addr > ctx->heap_end ||
        (addr >= M68KEMU_ROM_BASE && addr < M68KEMU_ROM_END + M68KEMU_HEAP_HDR))
    {
        if (ctx->trace_calls) bug("[m68kemu] FreeMem of %08lx (size %lu): not heap memory, ignored\n", (unsigned long)addr, (unsigned long)size);
        return;
    }
    r = M68KEmu_HeapRegion(ctx, blk);
    blk_size = m68k_read32(ctx, blk);
    if (blk_size < M68KEMU_HEAP_HDR || (blk_size & MEM_BLOCKMASK) || blk_size > r->end - blk)
    {
        if (ctx->trace_calls) bug("[m68kemu] FreeMem of %08lx: bad block header %08lx, ignored\n", (unsigned long)addr, (unsigned long)blk_size);
        return;
    }
    for (cur = r->free; cur; cur = m68k_read32(ctx, cur + FB_NEXT))
    {
        ULONG cs = m68k_read32(ctx, cur + FB_SIZE);
        if (blk >= cur && blk < cur + cs)
        {
            if (ctx->trace_calls) bug("[m68kemu] FreeMem of %08lx: already free, ignored\n", (unsigned long)addr);
            return;
        }
        if (cur > blk) break;
    }
    m68k_heap_track_del(ctx, blk);
    r->avail += blk_size;
    if (ctx->num_gobjs)
        M68KEmu_GuestObjectsFreed(ctx, blk, blk + blk_size);   /* objects 68k classes made in this block are gone */
    if (ctx->num_own_rps)
        m68k_own_rps_freed(ctx, blk, blk + blk_size);
    /* This removes shadow_map[] entries. msgport_invalidate_aliases() calls
       here from inside its own walk of shadow_map[]; that is safe only
       because the block it frees is a MsgPort shadow the emulator made,
       which a port twin never lies inside (m68k_port_twin() finds the
       shadow first). A new caller that walks shadow_map[] around this call
       must allow for entries moving. */
    if (ctx->num_port_twins)
        m68k_port_twins_freed(ctx, blk, blk + blk_size);

    /* Insert in address order */
    prev = 0;
    cur  = r->free;
    while (cur && cur < blk)
    {
        prev = cur;
        cur  = m68k_read32(ctx, cur + FB_NEXT);
    }

    m68k_write32(ctx, blk + FB_SIZE, blk_size);
    m68k_write32(ctx, blk + FB_NEXT, cur);

    if (prev)
        m68k_write32(ctx, prev + FB_NEXT, blk);
    else
        r->free = blk;

    /* Coalesce forward */
    if (cur && (blk + blk_size) == cur)
    {
        ULONG cur_size = m68k_read32(ctx, cur + FB_SIZE);
        m68k_write32(ctx, blk + FB_SIZE, blk_size + cur_size);
        m68k_write32(ctx, blk + FB_NEXT, m68k_read32(ctx, cur + FB_NEXT));
        blk_size += cur_size;
    }

    /* Coalesce backward */
    if (prev)
    {
        ULONG prev_size = m68k_read32(ctx, prev + FB_SIZE);
        if ((prev + prev_size) == blk)
        {
            m68k_write32(ctx, prev + FB_SIZE, prev_size + blk_size);
            m68k_write32(ctx, prev + FB_NEXT, m68k_read32(ctx, blk + FB_NEXT));
        }
    }
    heap_publish(ctx, r);
}

/* Copy a seglist LoadSeg() built from a hunk file into containment. dos
   relocated the segments to their host addresses; the relocation list it
   kept (GSLI_68KRELOCS) is applied again for the containment addresses.

   The seglist and that list are read to the end before anything is placed
   in containment: a segment whose allocation cannot be what it says, a
   list that is not answered or was lost, a group that names a segment the
   seglist does not have, a kind that is none of the three or an offset
   outside its segment refuses the seglist, and nothing has been allocated
   or changed then. After that only a failed allocation can stop the copy;
   the blocks placed so far are given back. The fields of the context are
   set when the copy is whole. */
ULONG M68KEmu_LoadHunks(struct M68KEmuContext *ctx, BPTR segList)
{
    BPTR seg;
    ULONG nseg = 0, i, g, k;
    UBYTE **host;
    ULONG *cont, *size;
    struct HunkRelocTable *relocs = NULL;
    const struct HunkMemTable *memory = NULL;
    const ULONG *requirements = NULL;
    struct TagItem tags[] =
    {
        { GSLI_68KRELOCS,  (IPTR)&relocs },
        { GSLI_68KHUNKMEM, (IPTR)&memory },
        { TAG_DONE,       0             }
    };

    /* Every copy needs its two words in containment: a list of more
       segments than fit cannot be copied, and one that does not end is not
       followed for ever. */
    for (seg = segList; seg; seg = AROS_SEG_NEXT(seg))
    {
        if (++nseg > ctx->mem_size / 8)
        {
            bug("[m68kemu] seglist %p has more segments than fit, cannot run it\n", BADDR(segList));
            return 0;
        }
    }
    if (!nseg)
        return 0;

    host = AllocVec(nseg * (sizeof(*host) + sizeof(*cont) + sizeof(*size)), MEMF_CLEAR);
    if (!host)
        return 0;
    cont = (ULONG *)(host + nseg);
    size = cont + nseg;

    /* The segments as dos allocated them - see dos/bptr.h for the layout */
    for (seg = segList, i = 0; seg && i < nseg; seg = AROS_SEG_NEXT(seg), i++)
    {
        ULONG alloc_size = AROS_SEG_SIZE(seg);
        ULONG data_size  = AROS_SEG_DATALEN(seg);

        /* an allocation smaller than its own header, or data that
           cannot lie in containment behind the two words of the copy */
        if (alloc_size < (ULONG)AROS_SEG_HEADER || data_size > ctx->mem_size - 8)
        {
            bug("[m68kemu] segment %lu of seglist %p has an unusable size (%lu), cannot run it\n",
                (unsigned long)i, BADDR(segList), (unsigned long)alloc_size);
            goto refuse;
        }
        host[i] = AROS_SEG_DATA(seg);
        size[i] = data_size;
    }
    if (seg || i != nseg)
        goto refuse;

    /* The relocations dos applied. Without them the copy would keep the
       low 32 bits of host addresses in every relocated longword. */
    if (!GetSegListInfo(segList, tags) || !relocs)
    {
        bug("[m68kemu] seglist %p has no relocation list, cannot run it\n", BADDR(segList));
        goto refuse;
    }
    if (relocs->hrt_Groups == 0xFFFFFFFFUL)
    {
        bug("[m68kemu] relocation list of seglist %p was lost, cannot run it\n", BADDR(segList));
        goto refuse;
    }
    if (relocs->hrt_Groups && !relocs->hrt_Group)
    {
        bug("[m68kemu] relocation list of seglist %p has no groups, cannot run it\n", BADDR(segList));
        goto refuse;
    }
    for (g = 0; g < relocs->hrt_Groups; g++)
    {
        const struct HunkRelocGroup *grp = &relocs->hrt_Group[g];

        if (grp->hrg_Hunk >= nseg || grp->hrg_Target >= nseg)
        {
            bug("[m68kemu] bad relocation group %lu (hunk %lu target %lu)\n",
                (unsigned long)g, (unsigned long)grp->hrg_Hunk, (unsigned long)grp->hrg_Target);
            goto refuse;
        }
        if (grp->hrg_Kind != HUNKRELOC_ABS && grp->hrg_Kind != HUNKRELOC_REL && grp->hrg_Kind != HUNKRELOC_BASE)
        {
            bug("[m68kemu] relocation group %lu has an unknown kind (%lu)\n",
                (unsigned long)g, (unsigned long)grp->hrg_Kind);
            goto refuse;
        }
        if (grp->hrg_Count && !grp->hrg_Offsets)
        {
            bug("[m68kemu] relocation group %lu has no offsets\n", (unsigned long)g);
            goto refuse;
        }
        for (k = 0; k < grp->hrg_Count; k++)
        {
            ULONG off = grp->hrg_Offsets[k];

            if (off >= size[grp->hrg_Hunk] || size[grp->hrg_Hunk] - off < 4)
            {
                bug("[m68kemu] bad relocation offset %lu in hunk %lu\n",
                    (unsigned long)off, (unsigned long)grp->hrg_Hunk);
                goto refuse;
            }
        }
    }

    if (memory && memory->hmt_Count == nseg)
        requirements = memory->hmt_Requirements;

    /* Place the copies as LoadSeg() lays a segment out: ULONG size, BPTR
       next, data. A required memory region must have room for the hunk. */
    for (i = 0; i < nseg; i++)
    {
        ULONG req = requirements ? requirements[i] : 0;
        ULONG block = M68KEmu_HeapAlloc(ctx, size[i] + 8, req | MEMF_CLEAR);

        /* filled below without the accessors: what the heap answers has to
           be a span of containment */
        if (!block || !m68k_in_mem(ctx, block, size[i] + 8))
            goto fail;
        m68k_write32(ctx, block, size[i] + 8);
        if (i > 0)
            m68k_write32(ctx, cont[i - 1] - 4, (block + 4) >> 2);
        cont[i] = block + 8;
        /* a segment without contents has nothing to copy, and at the very
           end of containment no address a copy could be given */
        if (size[i])
            CopyMem(host[i], m68k_to_host(ctx, cont[i]), size[i]);
    }

    /* Apply the list. Every index, kind and offset in it was checked
       above. A longword of 68k code need not lie on a multiple of four:
       it is read and written through the accessors. */
    for (g = 0; g < relocs->hrt_Groups; g++)
    {
        const struct HunkRelocGroup *grp = &relocs->hrt_Group[g];

        for (k = 0; k < grp->hrg_Count; k++)
        {
            ULONG off = grp->hrg_Offsets[k];
            ULONG addr = cont[grp->hrg_Hunk] + off;
            ULONG val = m68k_read32(ctx, addr), original;

            if (grp->hrg_Kind == HUNKRELOC_REL)
            {
                original = val + (ULONG)(IPTR)(host[grp->hrg_Hunk] + off) - (ULONG)(IPTR)host[grp->hrg_Target];
                val = cont[grp->hrg_Target] + original - (cont[grp->hrg_Hunk] + off);
            }
            else if (grp->hrg_Kind == HUNKRELOC_BASE)
            {
                original = val + (ULONG)(IPTR)host[grp->hrg_Hunk] - (ULONG)(IPTR)host[grp->hrg_Target];
                val = cont[grp->hrg_Target] + original - cont[grp->hrg_Hunk];
            }
            else
            {
                original = val - (ULONG)(IPTR)host[grp->hrg_Target];
                val = cont[grp->hrg_Target] + original;
            }
            m68k_write32(ctx, addr, val);
        }
    }

    {
        ULONG entry_point = cont[0];

        ctx->entry_point = entry_point;
        ctx->seg_start   = entry_point;
        FreeVec(host);
        m68k_engine_invalidate(ctx);       /* 68k code was written: what an engine translated there is void */
        return entry_point;
    }

fail:
    for (i = 0; i < nseg; i++)
    {
        if (cont[i])
            M68KEmu_HeapFree(ctx, cont[i] - 8, size[i] + 8);
    }
    m68k_engine_invalidate(ctx);           /* what was written is given back */
refuse:
    FreeVec(host);
    return 0;
}

/* Only libraries have a native library name to look up. Opening a device or
   resource as a library can load a second copy from the program's directory. */
static ULONG setup_base(struct M68KEmuContext *ctx, UWORD lib_id,
                        const char *name, const char *lib_name, UWORD num_vectors,
                        const struct M68KThunkEntry *thunks, ULONG num_thunks,
                        const struct M68KThunkEntry *gen_thunks, ULONG num_gen_thunks)
{
    ULONG vectors_size, total_size, region_offset, base_addr;
    UWORD i;

    if (ctx->num_libs >= M68KEMU_MAX_LIBS)
        return 0;

    /* Programs read fields of the well-known bases (GfxBase->ActiView,
       IntuitionBase->FirstScreen, DosLibrary->dl_Root): give those bases
       their full m68k layout, synced from the native library. */
    static const struct { const char *lib; const char *layout; } base_layouts[] =
    {
        { "graphics.library",  "GfxBase"       },
        { "intuition.library", "IntuitionBase" },
        { "dos.library",       "DosLibrary"    },
        { NULL, NULL }
    };
    const struct M68KStructLayout *base_layout = NULL;
    ULONG base_size = (lib_id == 0) ? M68K_SIZEOF_EXECBASE : M68K_SIZEOF_LIBRARY;

    if (lib_name && lib_id != 0)
    {
        for (i = 0; base_layouts[i].lib; i++)
            if (strcmp(lib_name, base_layouts[i].lib) == 0)
            {
                base_layout = shadow_find_layout(base_layouts[i].layout);
                if (base_layout && base_layout->m68k_size > base_size)
                    base_size = base_layout->m68k_size;
                break;
            }
    }

    vectors_size = (ULONG)num_vectors * M68K_JT_SLOT_SIZE;
    total_size   = vectors_size + base_size;

    /* Find next free spot in LIBBASE_REGION */
    region_offset = M68KEMU_LIBBASE_REGION;
    for (i = 0; i < ctx->num_libs; i++)
    {
        ULONG lib_end = ctx->libs[i].m68k_addr + ctx->libs[i].pos_size;
        if (lib_end > region_offset)
            region_offset = (lib_end + 3) & ~3;
    }

    if (region_offset + total_size > M68KEMU_LIBBASE_REGION + M68KEMU_LIBBASE_SIZE)
        return 0;

    base_addr = region_offset + vectors_size;

    /* Fill ALL jump vector slots with A-line trap + NOP + NOP */
    for (i = 0; i < num_vectors; i++)
    {
        ULONG slot_addr = base_addr - ((ULONG)(i + 1) * M68K_JT_SLOT_SIZE);
        m68k_write16(ctx, slot_addr,     M68K_OP_ALINE);
        m68k_write16(ctx, slot_addr + 2, M68K_OP_NOP);
        m68k_write16(ctx, slot_addr + 4, M68K_OP_NOP);
    }

    /* A program reads the base as a struct Library: AROS startup code checks
       lib_Version against the version it was built for. Report the native
       library's numbers. */
    {
        struct Library *native = (lib_name) ? OpenLibrary((CONST_STRPTR)lib_name, 0) : NULL;
        UWORD ver = native ? native->lib_Version : 0;
        UWORD rev = native ? native->lib_Revision : 0;

        /* Built-in 68k math libraries provide the AmigaOS 3.1 API. */
        if (!native && lib_name)
        {
            for (ULONG i = 0; i < m68kemu_math_libs_count; i++)
                if (strcmp(lib_name, m68kemu_math_libs[i].name) == 0)
                {
                    ver = 40;
                    break;
                }
        }
        if (native && base_layout)
        {
            shadow_register(ctx, base_addr, native, base_layout->shadow_type);
            shadow_sync(ctx, base_layout, base_addr, native);
            if (strcmp(lib_name, "intuition.library") == 0)
                m68k_publish_screens(ctx, base_addr, native);
            else if (strcmp(lib_name, "graphics.library") == 0)
                m68k_publish_gfxbase(ctx, base_addr, native);
        }
        if (native)
            CloseLibrary(native);
        m68k_write16(ctx, base_addr + 8, (UWORD)NT_LIBRARY << 8);     /* ln_Type, ln_Pri */
        m68k_write16(ctx, base_addr + 16, (UWORD)vectors_size);       /* lib_NegSize */
        m68k_write16(ctx, base_addr + 18, (UWORD)base_size);          /* lib_PosSize */
        m68k_write16(ctx, base_addr + M68K_LIB_VERSION, ver);
        m68k_write16(ctx, base_addr + M68K_LIB_REVISION, rev);
    }

    ctx->libs[ctx->num_libs].m68k_addr   = base_addr;
    ctx->libs[ctx->num_libs].pos_size    = base_size;
    ctx->libs[ctx->num_libs].jt_start    = base_addr - vectors_size;
    ctx->libs[ctx->num_libs].lib_id      = lib_id;
    ctx->libs[ctx->num_libs].num_vectors = num_vectors;
    ctx->libs[ctx->num_libs].thunks      = thunks;
    ctx->libs[ctx->num_libs].num_thunks  = num_thunks;
    ctx->libs[ctx->num_libs].gen_thunks   = gen_thunks;
    ctx->libs[ctx->num_libs].num_gen_thunks = num_gen_thunks;
    if (name)
    {
        snprintf(ctx->libs[ctx->num_libs].name, sizeof(ctx->libs[ctx->num_libs].name), "%s", name);
    }
    ctx->num_libs++;
    m68k_publish_base(ctx, base_addr, name);

    m68k_engine_invalidate(ctx);       /* 68k code was written: what an engine translated there is void */
    return base_addr;
}

ULONG M68KEmu_SetupLibBase(struct M68KEmuContext *ctx, UWORD lib_id,
                            const char *name, UWORD num_vectors,
                            const struct M68KThunkEntry *thunks, ULONG num_thunks,
                            const struct M68KThunkEntry *gen_thunks, ULONG num_gen_thunks)
{
    return setup_base(ctx, lib_id, name, name, num_vectors, thunks, num_thunks,
                      gen_thunks, num_gen_thunks);
}

ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                    UWORD num_vectors, const struct M68KThunkEntry *thunks,
                                    ULONG num_thunks)
{
    return setup_base(ctx, ctx->num_libs, name, NULL, num_vectors, thunks, num_thunks, NULL, 0);
}

ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{
    UWORD i;
    if (!name) return 0;
    for (i = 0; i < ctx->num_libs; i++)
        if (strcmp(ctx->libs[i].name, name) == 0)
            return ctx->libs[i].m68k_addr;
    return 0;
}

/* ── Hunk file loader (from raw memory buffer) ────────────────────── */

/* Hunk constants now in m68kemu_offsets.h */

static ULONG rd32(UBYTE **p)
{
    ULONG v = ((ULONG)(*p)[0] << 24) | ((ULONG)(*p)[1] << 16) |
              ((ULONG)(*p)[2] << 8)  |  (ULONG)(*p)[3];
    *p += 4;
    return v;
}

ULONG M68KEmu_LoadHunksFromMemory(struct M68KEmuContext *ctx, UBYTE *data, LONG size)
{
    UBYTE *p = data;
    UBYTE *end = data + size;
    ULONG magic, num_hunks, first, last, hunks;
    ULONG *hunk_sizes = NULL;
    ULONG *hunk_addrs = NULL;
    ULONG *hunk_reqs = NULL;
    ULONG i, entry_point = 0;

    if (p + 4 > end) return 0;
    magic = rd32(&p);
    if (magic != HUNK_HEADER) return 0;

    /* Skip resident library names */
    while (p + 4 <= end)
    {
        ULONG n = rd32(&p);
        if (n == 0) break;
        /* a name that does not lie in the file */
        if (n > (ULONG)(end - p) / 4) return 0;
        p += n * 4;
    }

    if (p + 12 > end) return 0;
    num_hunks = rd32(&p);
    first     = rd32(&p);
    last      = rd32(&p);

    if (num_hunks == 0 || num_hunks > 100) return 0;

    /* The header gives the size of the hunk table, then the first and the
       last hunk of it that this file loads: the size words that follow are
       those of the hunks first..last, as InternalLoadSeg_AOS() of dos reads
       them, and the hunk numbers in the relocation blocks are numbers of
       that table. An ordinary load file has first 0 and last one below the
       table size. A range that is no part of the table is not a header. */
    if (first > last || last >= num_hunks) return 0;
    hunks = last - first + 1;

    /* Read hunk sizes (in longwords) */
    hunk_sizes = (ULONG *)AllocMem(hunks * sizeof(ULONG), MEMF_CLEAR);
    hunk_addrs = (ULONG *)AllocMem(hunks * sizeof(ULONG), MEMF_CLEAR);
    hunk_reqs  = (ULONG *)AllocMem(hunks * sizeof(ULONG), MEMF_CLEAR);
    if (!hunk_sizes || !hunk_addrs || !hunk_reqs) goto fail;

    for (i = 0; i < hunks; i++)
    {
        ULONG v, reqs;

        if (p + 4 > end) goto fail;
        v = rd32(&p);
        /* bits 30/31: Chip or Fast RAM; both set, the requirements follow */
        reqs = (v >> 30) == 1 ? MEMF_CHIP : (v >> 30) == 2 ? MEMF_FAST : 0;
        if ((v >> 30) == 3)
        {
            if (p + 4 > end) goto fail;
            reqs = rd32(&p) & (MEMF_CHIP | MEMF_FAST);
        }
        hunk_sizes[i] = (v & HUNK_TYPE_MASK) * 4;
        hunk_reqs[i] = reqs;
        /* A hunk that cannot lie in containment. Refusing it here also
           keeps the size plus the two words before the data from wrapping
           below, where the block is allocated, cleared and filled. */
        if (hunk_sizes[i] > ctx->mem_size) goto fail;
    }

    /* Allocate space for each hunk in containment memory, cleared: BSS and
       the part of a hunk its block does not fill read as zero */
    for (i = 0; i < hunks; i++)
    {
        ULONG addr = M68KEmu_HeapAlloc(ctx, hunk_sizes[i] + 8, hunk_reqs[i]);
        if (!addr && hunk_reqs[i]) addr = M68KEmu_HeapAlloc(ctx, hunk_sizes[i] + 8, 0);
        if (!addr) goto fail;
        /* cleared and filled below without the accessors: what the heap
           answers has to be a span of containment */
        if (!m68k_in_mem(ctx, addr, hunk_sizes[i] + 8)) goto fail;
        memset(ctx->mem + addr, 0, hunk_sizes[i] + 8);
        /* as LoadSeg() lays it out: ULONG size, BPTR next, data */
        m68k_write32(ctx, addr, hunk_sizes[i] + 8);
        if (i > 0)
            m68k_write32(ctx, hunk_addrs[i - 1] - 4, (addr + 4) >> 2);
        hunk_addrs[i] = addr + 8;
        if (i == 0) entry_point = addr + 8;
    }

    /* Parse hunk contents */
    i = 0;
    while (p + 4 <= end)
    {
        ULONG type = rd32(&p) & HUNK_TYPE_MASK;

        if (type == HUNK_CODE || type == HUNK_DATA)
        {
            if (p + 4 > end) goto fail;
            ULONG longs = rd32(&p) & HUNK_TYPE_MASK;
            ULONG bytes = longs * 4;
            if (bytes > (ULONG)(end - p) || i >= hunks || bytes > hunk_sizes[i]) goto fail;

            /* Copy data into containment space. A block without contents
               has nothing to copy, and a hunk of no bytes at the very end
               of containment has no address a copy could be given */
            if (bytes)
                memcpy(m68k_to_host(ctx, hunk_addrs[i]), p, bytes);
            p += bytes;
        }
        else if (type == HUNK_BSS)
        {
            ULONG longs;

            /* The block is its length alone, in longwords as for CODE and
               DATA; the hunk is already zeroed. It has to be a hunk of
               this file and no longer than the header says that hunk is */
            if (p + 4 > end) goto fail;
            longs = rd32(&p) & HUNK_TYPE_MASK;
            if (i >= hunks || longs > hunk_sizes[i] / 4) goto fail;
        }
        else if (type == HUNK_RELOC32)
        {
            /* Groups of a count, a target hunk and that many offsets; a
               zero count ends the block. A file that ends where the next
               count belongs is cut inside this block and is refused, as
               the 16-bit forms below refuse it. A file that ends between
               two whole blocks is another matter and is not changed here */
            for (;;)
            {
                if (p + 4 > end) goto fail;
                ULONG count = rd32(&p);
                if (count == 0) break;
                if (p + 4 > end) goto fail;
                ULONG ref_hunk = rd32(&p);
                if (ref_hunk < first || ref_hunk > last) goto fail;

                ULONG ref_base = hunk_addrs[ref_hunk - first];
                ULONG j;
                for (j = 0; j < count; j++)
                {
                    if (p + 4 > end) goto fail;
                    ULONG offset = rd32(&p);
                    /* a longword that does not lie in the hunk it is said
                       to be in: the file is not relocated and not run */
                    if (i >= hunks || offset >= hunk_sizes[i] || hunk_sizes[i] - offset < 4)
                        goto fail;
                    {
                        ULONG addr = hunk_addrs[i] + offset;
                        ULONG val = m68k_read32(ctx, addr);
                        m68k_write32(ctx, addr, val + ref_base);
                    }
                }
            }
        }
        else if (type == HUNK_RELOC32SHORT || type == HUNK_DREL32 || type == HUNK_RELRELOC32)
        {
            /* 16-bit counts, hunk numbers and offsets, padded to a long;
               RELRELOC32 adds the distance from the relocated longword to
               the target hunk, as LoadSeg() does */
            const UBYTE *start = p;
            for (;;)
            {
                ULONG count, ref_hunk, j;

                if (p + 2 > end) goto fail;
                count = (p[0] << 8) | p[1]; p += 2;
                if (count == 0) break;
                if (p + 2 > end) goto fail;
                ref_hunk = (p[0] << 8) | p[1]; p += 2;
                if (ref_hunk < first || ref_hunk > last || i >= hunks) goto fail;
                for (j = 0; j < count; j++)
                {
                    ULONG offset;

                    if (p + 2 > end) goto fail;
                    offset = (p[0] << 8) | p[1]; p += 2;
                    if (offset >= hunk_sizes[i] || hunk_sizes[i] - offset < 4)
                        goto fail;
                    {
                        ULONG addr = hunk_addrs[i] + offset;
                        ULONG add = type == HUNK_RELRELOC32 ? hunk_addrs[ref_hunk - first] - addr
                                                            : hunk_addrs[ref_hunk - first];
                        m68k_write32(ctx, addr, m68k_read32(ctx, addr) + add);
                    }
                }
            }
            if ((p - start) & 2)
                p = end - p >= 2 ? p + 2 : end;
        }
        else if (type == HUNK_SYMBOL)
        {
            for (;;)
            {
                ULONG n;

                if (p + 4 > end) goto fail;
                n = rd32(&p) & 0x00FFFFFF;
                if (n == 0) break;
                if (4 * (n + 1) > (ULONG)(end - p)) goto fail;
                p += 4 * (n + 1);
            }
        }
        else if (type == HUNK_DEBUG || type == HUNK_NAME)
        {
            ULONG n;

            if (p + 4 > end) goto fail;
            n = rd32(&p);
            if (n > (ULONG)(end - p) / 4) goto fail;
            p += 4 * n;
        }
        else if (type == HUNK_END)
        {
            i++;
        }
        else
        {
            m68k_log(ctx, "hunk file: block type %lx is not supported", (unsigned long)type);
            goto fail;
        }
    }

    ctx->entry_point = entry_point;
    ctx->seg_start   = entry_point;

    /* The span this file occupies: the heap allocates top down, so a
       later hunk can sit below the first one */
    ctx->load_lo = 0xFFFFFFFF;
    ctx->load_hi = 0;
    for (i = 0; i < hunks; i++)
    {
        if (hunk_addrs[i] < ctx->load_lo) ctx->load_lo = hunk_addrs[i];
        if (hunk_addrs[i] + hunk_sizes[i] > ctx->load_hi) ctx->load_hi = hunk_addrs[i] + hunk_sizes[i];
    }

    FreeMem(hunk_sizes, hunks * sizeof(ULONG));
    FreeMem(hunk_addrs, hunks * sizeof(ULONG));
    FreeMem(hunk_reqs, hunks * sizeof(ULONG));
    m68k_engine_invalidate(ctx);       /* 68k code was written: what an engine translated there is void */
    return entry_point;

fail:
    if (hunk_addrs) {
        for (i = 0; i < hunks; i++) {
            if (hunk_addrs[i])
                M68KEmu_HeapFree(ctx, hunk_addrs[i] - 8, hunk_sizes[i] + 8);
        }
        FreeMem(hunk_addrs, hunks * sizeof(ULONG));
    }
    if (hunk_sizes) FreeMem(hunk_sizes, hunks * sizeof(ULONG));
    if (hunk_reqs) FreeMem(hunk_reqs, hunks * sizeof(ULONG));
    m68k_engine_invalidate(ctx);           /* what was written is given back */
    return 0;
}

/* One hunk of an image that M68KEmu_LoadHunksFromMemory() placed, as
   LoadSeg() lays it out: ULONG size, BPTR next, data. Takes the address of
   the data of a hunk (the entry point is the data of the first hunk) and
   gives the size of that data and the address of the data of the next
   hunk, 0 after the last. FALSE when the two words before the data do not
   describe a block inside containment: nothing is taken from them then. */
BOOL M68KEmu_ImageHunk(struct M68KEmuContext *ctx, ULONG data, ULONG *size, ULONG *next)
{
    ULONG total, link;

    if (data < 8 || !m68k_in_mem(ctx, data - 8, 8))
        return FALSE;
    total = m68k_read32(ctx, data - 8);
    link  = m68k_read32(ctx, data - 4);
    if (total < 8 || !m68k_in_mem(ctx, data - 8, total))
        return FALSE;
    /* the link is the BPTR of the link word of the next block */
    if (link >= (ctx->mem_size >> 2))
        return FALSE;
    *size = total - 8;
    *next = link ? (link << 2) + 4 : 0;
    return TRUE;
}

/* Give back the hunks of an image that M68KEmu_LoadHunksFromMemory() placed
   and that is not going to be used. Only the blocks of that image's own
   chain are freed, each with the size it was allocated with. */
void M68KEmu_FreeImage(struct M68KEmuContext *ctx, ULONG entry)
{
    ULONG data = entry, hunks = 0;

    /* an image has at most 100 hunks, see M68KEmu_LoadHunksFromMemory() */
    while (data && hunks++ < 100)
    {
        ULONG size = 0, next = 0;

        if (!M68KEmu_ImageHunk(ctx, data, &size, &next))
            break;
        M68KEmu_HeapFree(ctx, data - 8, size + 8);
        data = next;
    }
}

/* Give back a copy M68KEmu_LoadHunks() made and that is not going to be
   run. The copy is chained as an image is, but a seglist has no limit of
   100 segments: the walk ends with the chain, or with the number of
   blocks containment can hold. */
void M68KEmu_FreeHunks(struct M68KEmuContext *ctx, ULONG entry)
{
    ULONG data = entry, left = ctx->mem_size / 8;

    while (data && left--)
    {
        ULONG size = 0, next = 0;

        if (!M68KEmu_ImageHunk(ctx, data, &size, &next))
            break;
        M68KEmu_HeapFree(ctx, data - 8, size + 8);
        data = next;
    }
}

/* the record of a copy M68KEmu_LoadHunks() has just made: the heap
   block of each segment, address and size, walked from the entry by
   M68KEmu_ImageHunk(). Nothing of the program has run since the copy was
   written, so its size and link words are still the copy's own; from here
   on only the record is used. FALSE when the walk does not end where the
   chain does, or when there is no native memory for the record: nothing is
   kept then. */
static BOOL guest_seg_record(struct M68KEmuContext *ctx, struct M68KGuestSeg *rec, ULONG entry)
{
    ULONG data = entry, n = 0, left = ctx->mem_size / 8, size, next;
    ULONG *blocks;

    while (data)
    {
        if (!left-- || !M68KEmu_ImageHunk(ctx, data, &size, &next))
            return FALSE;
        n++;
        data = next;
    }
    if (!n || !(blocks = AllocVec(n * 2 * sizeof(ULONG), MEMF_ANY)))
        return FALSE;
    for (data = entry, n = 0; data; data = next, n++)
    {
        M68KEmu_ImageHunk(ctx, data, &size, &next);
        blocks[2 * n] = data - 8;
        blocks[2 * n + 1] = size + 8;
    }
    rec->entry = entry;
    rec->nblocks = n;
    rec->blocks = blocks;
    return TRUE;
}

/* give back the blocks of a record, each with the size it was
   allocated with, and the record's native memory */
static void guest_seg_free(struct M68KEmuContext *ctx, struct M68KGuestSeg *rec)
{
    ULONG i;

    for (i = 0; i < rec->nblocks; i++)
        M68KEmu_HeapFree(ctx, rec->blocks[2 * i], rec->blocks[2 * i + 1]);
    FreeVec(rec->blocks);
    if (rec->native)
        UnLoadSeg(rec->native);
    rec->native = BNULL;
    rec->blocks = NULL;
    rec->nblocks = 0;
    rec->entry = 0;
    m68k_engine_invalidate(ctx);       /* 68k code was given back: what an engine translated there is void */
}

/* what a 68k program gets from LoadSeg() or NewLoadSeg() for the
   seglist dos loaded. A seglist of a 68k hunk file (GSLI_68KHUNK) is copied
   into containment by M68KEmu_LoadHunks(), which applies the relocations
   dos kept again for the containment addresses. The record retains DOS's
   original for native DOS calls. The program gets the BPTR of the link word,
   so that BADDR(seg) + 4 is the data of the first hunk, as on AmigaOS, and
   the copy is recorded as the program's (guest_seg_record). A seglist that
   is not 68k code (a native program) goes out as a handle, as before.
   Whenever the program gets 0, dos's seglist has been unloaded and nothing
   of a copy is kept; IoErr() says why: ERROR_BAD_HUNK for a 68k seglist
   without the relocation list a copy needs, ERROR_NO_FREE_STORE when the
   copy, its record or a handle could not be had. The program's own entry
   point and segment start stay as they are. */
ULONG M68KEmu_SegListOut(struct M68KEmuContext *ctx, BPTR native)
{
    /* dos writes both answers through the tag list: the first hunk, the relocations */
    IPTR info[2] = { 0, 0 };
    struct TagItem tags[] =
    {
        { GSLI_68KHUNK,   (IPTR)&info[0] },
        { GSLI_68KRELOCS, (IPTR)&info[1] },
        { TAG_DONE,       0              }
    };
    struct HunkRelocTable *relocs;
    ULONG entry, ep, ss;

    if (!native)
        return 0;
    if (!GetSegListInfo(native, tags) || !info[0])
    {
        ULONG v = m68k_bptr_out(ctx, native);

        if (!v)
        {
            UnLoadSeg(native);
            SetIoErr(ERROR_NO_FREE_STORE);
        }
        return v;
    }
    relocs = (struct HunkRelocTable *)info[1];
    if (!relocs || relocs->hrt_Groups == 0xFFFFFFFFUL)
    {
        UnLoadSeg(native);
        SetIoErr(ERROR_BAD_HUNK);
        return 0;
    }
    if (ctx->num_guest_segs >= M68KEMU_MAX_GUEST_SEGS)
    {
        m68k_log(ctx, "more than %d 68k seglists loaded at once: LoadSeg gives 0", M68KEMU_MAX_GUEST_SEGS);
        UnLoadSeg(native);
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }
    ep = ctx->entry_point;
    ss = ctx->seg_start;
    entry = M68KEmu_LoadHunks(ctx, native);
    ctx->entry_point = ep;
    ctx->seg_start = ss;
    if (!entry)
    {
        UnLoadSeg(native);
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }
    if (!guest_seg_record(ctx, &ctx->guest_segs[ctx->num_guest_segs], entry))
    {
        UnLoadSeg(native);
        M68KEmu_FreeHunks(ctx, entry);   /* the copy made just now: its words are still its own */
        m68k_engine_invalidate(ctx);
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }
    ctx->guest_segs[ctx->num_guest_segs++].native = native;
    return (entry - 4) >> 2;
}

/* the record of a copy LoadSeg() made, by the BPTR the program was
   given; -1 for any other value */
static LONG guest_seg_index(struct M68KEmuContext *ctx, ULONG seglist)
{
    ULONG entry;
    UWORD i;

    if (!seglist || seglist >= 0x40000000UL)
        return -1;
    entry = (seglist << 2) + 4;
    for (i = 0; i < ctx->num_guest_segs; i++)
        if (ctx->guest_segs[i].entry == entry)
            return i;
    return -1;
}

/* the record leaves the program's table (its blocks are not touched) */
static void guest_seg_forget(struct M68KEmuContext *ctx, LONG i)
{
    ctx->guest_segs[i] = ctx->guest_segs[--ctx->num_guest_segs];
    ctx->guest_segs[ctx->num_guest_segs].entry = 0;
    ctx->guest_segs[ctx->num_guest_segs].nblocks = 0;
    ctx->guest_segs[ctx->num_guest_segs].blocks = NULL;
    ctx->guest_segs[ctx->num_guest_segs].native = BNULL;
}

BPTR M68KEmu_SegListNative(struct M68KEmuContext *ctx, ULONG seglist)
{
    LONG i = guest_seg_index(ctx, seglist);

    return i >= 0 ? ctx->guest_segs[i].native : BNULL;
}

/* whether a value is a copy LoadSeg() made and the program holds */
BOOL M68KEmu_SegListGuest(struct M68KEmuContext *ctx, ULONG seglist)
{
    return guest_seg_index(ctx, seglist) >= 0;
}

/* a process started with a copy LoadSeg() made and NP_FreeSeglist
   takes it, record and all, into *to: from then it is not the program's to
   UnLoadSeg(), and the child gives it back at its end with
   M68KEmu_SegListFreeOwned(). FALSE, and *to untouched, for any other value. */
BOOL M68KEmu_SegListTake(struct M68KEmuContext *ctx, ULONG seglist, struct M68KGuestSeg *to)
{
    LONG i = guest_seg_index(ctx, seglist);

    if (i < 0)
        return FALSE;
    *to = ctx->guest_segs[i];
    guest_seg_forget(ctx, i);
    return TRUE;
}

/* UnLoadSeg() of a copy LoadSeg() made: its blocks are given back by
   its record, and the record goes. FALSE for any other value, which is left
   alone. */
BOOL M68KEmu_SegListRelease(struct M68KEmuContext *ctx, ULONG seglist)
{
    LONG i = guest_seg_index(ctx, seglist);
    struct M68KGuestSeg rec;

    if (i < 0)
        return FALSE;
    rec = ctx->guest_segs[i];
    guest_seg_forget(ctx, i);
    guest_seg_free(ctx, &rec);
    return TRUE;
}

/* the end of a child that took a copy: given back by its record */
void M68KEmu_SegListFreeOwned(struct M68KEmuContext *ctx, struct M68KGuestSeg *seg)
{
    if (seg && seg->blocks)
        guest_seg_free(ctx, seg);
}

/* The guest arena is freed as a whole. Release the remaining DOS seglists
   and the records that owned them. */
void M68KEmu_SegListsDone(struct M68KEmuContext *ctx)
{
    while (ctx->num_guest_segs)
    {
        struct M68KGuestSeg *rec = &ctx->guest_segs[--ctx->num_guest_segs];

        FreeVec(rec->blocks);
        UnLoadSeg(rec->native);
        rec->native = BNULL;
        rec->blocks = NULL;
        rec->nblocks = 0;
        rec->entry = 0;
    }
}

/* Auto-open libraries: scan containment memory for the C startup pattern:
   N zero longwords (base pointers) followed immediately by N
   consecutive NUL-terminated ".library" name strings. */
void M68KEmu_AutoOpenLibs(struct M68KEmuContext *ctx)
{
    UBYTE *base = ctx->mem;
    ULONG sz = ctx->mem_size;
    ULONG off = M68KEMU_HEAP_BASE;

    while (off + 10 < sz)
    {
        if (base[off] != '.' || memcmp(base + off, ".library", 8) != 0 ||
            base[off + 8] != 0)
        {
            off++;
            continue;
        }

        /* Found ".library\0" — scan back for name start */
        ULONG name_start = off;
        while (name_start > 0 && base[name_start - 1] >= 0x20 &&
               base[name_start - 1] < 0x7f)
            name_start--;

        /* Collect consecutive library name strings */
        ULONG names[16];
        ULONG count = 0;
        ULONG p = name_start;
        while (p < sz && count < 16)
        {
            ULONG q = p;
            while (q < sz && base[q] >= 0x20 && base[q] < 0x7f) q++;
            if (q >= p + 9 && q < sz && base[q] == 0 &&
                memcmp(base + q - 8, ".library", 8) == 0)
            {
                names[count++] = p;
                p = q + 1;
            }
            else
                break;
        }

        if (count == 0) { off++; continue; }

        /* Check if count*4 bytes before first name are all zero */
        if (names[0] < count * 4 + 4) { off = p; continue; }
        ULONG table_start = names[0] - count * 4;

        BOOL all_zero = TRUE;
        ULONG j;
        for (j = 0; j < count * 4; j++)
            if (base[table_start + j] != 0) { all_zero = FALSE; break; }

        if (!all_zero) { off = p; continue; }

        /* Fill base pointer slots */
        for (j = 0; j < count; j++)
        {
            const char *lname = (const char *)(base + names[j]);
            ULONG fakebase = M68KEmu_OpenLibrary(ctx, lname);
            if (fakebase)
                m68k_write32(ctx, table_start + j * 4, fakebase);
        }

        off = p;
    }
}

void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    if (ctx->low_trap_count++ < 8 && ctx->trace_calls)
        bug("[m68kemu] %s wrote into the vector table at %08x (dropped)\n", who, (unsigned)addr);
}
