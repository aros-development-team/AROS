/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)
*/
/* m68kemu_m68klib.c — Load m68k .library files into containment */

#include <stdio.h>
#include <aros/debug.h>
#include <exec/types.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>

#include <exec/nodes.h>
#include <exec/libraries.h>
#include <exec/memory.h>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"

/* RTC_MATCHWORD, RTF_AUTOINIT now in m68kemu_offsets.h (as M68K_RTC_MATCHWORD, M68K_RTF_AUTOINIT) */
#define NT_LIBRARY    9

/*
 * Load an m68k .library file from LIBS: into containment.
 * Scans for the Resident tag, reads the function table,
 * and builds a proper m68k jump table.
 *
 * Returns the m68k library base address, or 0 on failure.
 */
/* exec InitStruct() on m68k memory: command byte ddssnnnn - dd 00 copy n+1
   items here, 01 repeat one item n+1 times, 10 byte offset follows, 11
   24-bit offset follows; ss 00 LONG, 01 WORD, 10 BYTE; WORD/LONG data is
   word aligned; a zero command ends the table.
   The table comes from the file and is not trusted. FALSE, with the
   structure partly written, when a command or one of its items lies
   outside containment, when the size code is 3, or when an item would be
   written outside the size bytes of the structure at mem. */
static BOOL m68k_init_struct(struct M68KEmuContext *ctx, ULONG tab, ULONG mem, ULONG size)
{
    ULONG off = 0, p = tab;     /* off: where the next item goes, from mem */
    int guard = 0;

    if (!m68k_in_mem(ctx, mem, size))
        return FALSE;

    while (guard++ < 4096)
    {
        UBYTE cmd, kind, esize;
        ULONG count, i, sz, bytes;

        if (!m68k_in_mem(ctx, p, 1))
            return FALSE;
        cmd = ctx->mem[p++];
        kind = cmd >> 6;
        esize = (cmd >> 4) & 3;
        count = (cmd & 15) + 1;

        if (!cmd) break;
        if (esize == 3) return FALSE;
        sz = esize == 0 ? 4 : esize == 1 ? 2 : 1;
        if (kind == 2)
        {
            if (!m68k_in_mem(ctx, p, 1))
                return FALSE;
            off = ctx->mem[p++];
        }
        else if (kind == 3)
        {
            if (!m68k_in_mem(ctx, p, 3))
                return FALSE;
            off = (ULONG)ctx->mem[p] << 16 | (ULONG)ctx->mem[p + 1] << 8 | ctx->mem[p + 2];
            p += 3;
        }
        if (sz > 1 && (p & 1)) p++;
        /* exec word aligns the place of WORD and LONG items that follow on;
           an offset command says exactly where they go */
        if (sz > 1 && kind < 2 && ((mem + off) & 1)) off++;

        /* the items of this command, and the place they go to */
        bytes = count * sz;
        if (!m68k_in_mem(ctx, p, kind == 1 ? sz : bytes))
            return FALSE;
        if (off > size || bytes > size - off)
            return FALSE;
        for (i = 0; i < count; i++)
        {
            ULONG src = (kind == 1) ? p : p + i * sz;
            ULONG dst = mem + off;
            if (sz == 4) m68k_write32(ctx, dst, m68k_read32(ctx, src));
            else if (sz == 2) m68k_write16(ctx, dst, m68k_read16(ctx, src));
            else ctx->mem[dst] = ctx->mem[src];
            off += sz;
        }
        p += (kind == 1) ? sz : bytes;
        if (p & 1) p++;
    }
    return TRUE;
}

/* exec InitStruct() for the program: the table may write anywhere from mem
   to the end of memory. */
BOOL M68KEmu_InitStruct(struct M68KEmuContext *ctx, ULONG tab, ULONG mem)
{
    return m68k_init_struct(ctx, tab, mem, ctx->mem_size - mem);
}

/* The vectors of a function table, as exec's MakeFunctions() reads them:
   LONG addresses ending in -1, or, with rel, WORD displacements ending in
   the WORD -1. The table is not trusted: every entry that counts has to lie
   in containment. The number of vectors before the end; -1 when the table
   runs out of containment first; M68K_MAX_VECTORS + 1 when there is no end
   within M68K_MAX_VECTORS vectors. The loader cuts such a table at
   M68K_MAX_VECTORS, as it always has; MakeLibrary() and MakeFunctions()
   refuse it rather than build a library with vectors missing. */
static LONG m68k_count_vectors(struct M68KEmuContext *ctx, ULONG array, BOOL rel)
{
    for (LONG n = 0; n <= M68K_MAX_VECTORS; n++)
    {
        ULONG at = rel ? array + n * 2 : array + n * 4;

        if (!m68k_in_mem(ctx, at, rel ? 2 : 4))
            return n < M68K_MAX_VECTORS ? -1 : M68K_MAX_VECTORS + 1;
        if (rel ? m68k_read16(ctx, at) == 0xFFFF : m68k_read32(ctx, at) == M68K_FUNCTABLE_END)
            return n;
    }
    return M68K_MAX_VECTORS + 1;
}

/* The jump table below target, as exec's MakeFunctions() builds it: vector
   n, at target - 6n, is a JMP to the n-th address of the table, or, with
   rel, to disp plus the n-th displacement. A zero entry gets exec's empty
   vector. The table was counted by m68k_count_vectors(), and the caller has
   checked that the count slots below target lie in containment. Only 68k
   addresses go into the slots. */
static void m68k_put_vectors(struct M68KEmuContext *ctx, ULONG target, ULONG array, BOOL rel, ULONG disp, ULONG count)
{
    for (ULONG i = 0; i < count; i++)
    {
        ULONG slot = target - (i + 1) * M68K_JT_SLOT_SIZE;
        ULONG func;

        if (rel)
        {
            WORD d = (WORD)m68k_read16(ctx, array + i * 2);
            func = d ? disp + (LONG)d : 0;
        }
        else
            func = m68k_read32(ctx, array + i * 4);
        if (!func)
            func = M68K_EMPTY_VECTOR | ((i + 1) << 8);
        m68k_write16(ctx, slot, M68K_OP_JMP_ABS_L);
        m68k_write32(ctx, slot + 2, func);
    }
}

/* Nothing of an attempt that did not get as far as a usable library is
   kept. What goes back is exactly what that attempt took from the heap: the
   base with its jump table, when it was allocated already, and the hunks of
   the image, through the chain the loader gave them. Nothing is derived
   from a span of addresses, and nothing of the running program is touched. */
static ULONG m68k_library_abandon(struct M68KEmuContext *ctx, ULONG entry, ULONG region, ULONG total)
{
    if (region)
        M68KEmu_HeapFree(ctx, region, total);
    M68KEmu_FreeImage(ctx, entry);
    return 0;
}

/* Make room for one more record as well as the slots reserved by manual
   inits. Nothing keeps a pointer into this host table across guest calls:
   bases and reopen stubs are addresses in guest memory. */
static BOOL m68k_library_ensure_room(struct M68KEmuContext *ctx)
{
    ULONG used = (ULONG)ctx->num_m68klibs + ctx->reserved_m68klibs;
    ULONG capacity = ctx->cap_m68klibs;
    struct M68KLibraryRecord *records;

    if (used < capacity)
        return TRUE;
    if (used >= 0xffffu)     /* count and capacity are UWORDs */
        return FALSE;
    capacity = capacity ? capacity * 2 : 16;
    if (capacity > 0xffffu)
        capacity = 0xffffu;
    records = (struct M68KLibraryRecord *)AllocVec(capacity * sizeof(*records), MEMF_ANY);
    if (!records)
        return FALSE;
    if (ctx->num_m68klibs)
        memcpy(records, ctx->m68klibs, ctx->num_m68klibs * sizeof(*records));
    FreeVec(ctx->m68klibs);
    ctx->m68klibs = records;
    ctx->cap_m68klibs = capacity;
    return TRUE;
}

/* A 68k library base usable with the reopen code: even, with both its
   Open vector slot [base - 6, base) and its Library header
   [base, base + M68K_SIZEOF_LIBRARY) inside containment. */
static BOOL m68k_library_base_valid(struct M68KEmuContext *ctx, ULONG base)
{
    return !(base & 1) && base >= M68K_JT_SLOT_SIZE &&
           m68k_in_mem(ctx, base - M68K_JT_SLOT_SIZE,
                       M68K_JT_SLOT_SIZE + M68K_SIZEOF_LIBRARY);
}

/* Allocate the guest Open trampoline. It receives the requested version
   in D0 and returns the Open result, or 0 on a version mismatch. */
static ULONG m68k_reopen_alloc(struct M68KEmuContext *ctx)
{
    ULONG r = M68KEmu_HeapAlloc(ctx, M68K_REOPEN_BYTES, 0);

    return r && m68k_in_mem(ctx, r, M68K_REOPEN_BYTES) ? r : 0;
}

static void m68k_reopen_write(struct M68KEmuContext *ctx, ULONG r, ULONG base)
{
    static const UWORD reopen[M68K_REOPEN_BYTES / 2] = {
        0x48e7, 0x3f3e,             /* movem.l d2-d7/a2-a6,-(sp) */
        0x2c7c, 0, 0,               /* movea.l #base,a6 */
        0xb06e, M68K_LIB_VERSION,    /* cmp.w lib_Version(a6),d0 */
        0x6206,                     /* bhi.s reject (unsigned) */
        0x4eae, 0xfffa,             /* jsr -6(a6) */
        0x6002,                     /* bra.s done */
        0x7000,                     /* reject: moveq #0,d0 */
        0x4cdf, 0x7cfc,             /* done: movem.l (sp)+,d2-d7/a2-a6 */
        0x4e75 };                   /* rts */

    for (ULONG i = 0; i < M68K_REOPEN_BYTES / 2; i++)
        m68k_write16(ctx, r + 2 * i, reopen[i]);
    m68k_write32(ctx, r + 6, base);
    m68k_engine_invalidate(ctx);       /* includes any code emitted before the reopen stub */
}

/* The record of the 68k library at base, or -1 */
static LONG m68k_library_find_base(struct M68KEmuContext *ctx, ULONG base)
{
    for (UWORD i = 0; i < ctx->num_m68klibs; i++)
        if (ctx->m68klibs[i].base == base)
            return i;
    return -1;
}

/* Records a 68k library by name, for a later OpenLibrary() of that name;
   FALSE when the table has no unreserved room. */
static BOOL m68k_library_record(struct M68KEmuContext *ctx, const char *name, ULONG base, ULONG reopen)
{
    if ((ULONG)ctx->num_m68klibs + ctx->reserved_m68klibs >= ctx->cap_m68klibs)
        return FALSE;
    snprintf(ctx->m68klibs[ctx->num_m68klibs].name, sizeof(ctx->m68klibs[0].name), "%s", (const char *)FilePart((STRPTR)name));
    ctx->m68klibs[ctx->num_m68klibs].base = base;
    ctx->m68klibs[ctx->num_m68klibs].reopen = reopen;
    ctx->num_m68klibs++;
    return TRUE;
}

/* A Resident without RTF_AUTOINIT makes its library itself. As exec's
   InitResident() calls it on m68k (exec_platform.h), rt_Init runs with
   D0 = 0, A0 = the segment list, A4 = 0 and A6 = SysBase, and what it
   returns is the library. It runs here, as 68k code on a CPU of its own,
   because the loader needs the base it returns to record the library.
   Open then runs as it does for a library loaded already: the reopen code,
   with the version asked for, when the program's OpenLibrary returns, so
   what OpenLibrary returns is what the library's Open returns.
   One slot is reserved in ctx->m68klibs before rt_Init runs so nested loads
   or AddLibrary() calls cannot exhaust the table before this library is
   recorded; the reservation is always released when rt_Init returns. An
   init that calls AddLibrary() for its own base keeps that record if it fit
   beside the reservation, and otherwise commits into the reserved slot.
   A zero result rolls back registrations made during init, then frees the
   image and reopen code allocated by this load. A result that is not a
   Library with its Open vector slot in containment cannot be used and
   is not recorded either;
   the reopen code goes back and the image stays, since the init may have
   left code of it in use. */
static ULONG m68k_library_manual(struct M68KEmuContext *ctx, const char *name, ULONG version,
                                 ULONG entry, ULONG rt_Init)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    ULONG regs[15] = { 0 };
    ULONG base, r;
    LONG known;

    if ((rt_Init & 1) || !m68k_in_mem(ctx, rt_Init, 2))
    {
        m68k_log(ctx, "68k library %s: its init is not 68k code in memory", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }
    if (!m68k_library_ensure_room(ctx))
    {
        m68k_log(ctx, "68k library %s: no room to record another 68k library", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }
    /* Secure the reopen code before init can make guest-visible changes. */
    r = m68k_reopen_alloc(ctx);
    if (!r)
        return m68k_library_abandon(ctx, entry, 0, 0);

    UWORD libraries_before_init = ctx->num_m68klibs;
    ctx->reserved_m68klibs++;
    regs[8] = (entry - 4) >> 2;         /* A0: the segment list, a BPTR to the link before the first hunk */
    regs[14] = ctx->m68k_sysbase;       /* A6; D0 and A4 stay 0 */
    base = M68KEmu_Call68k(ctx, ts->cur_cpu, rt_Init, regs);
    ctx->reserved_m68klibs--;

    if (!base)
    {
        /* An init can register its own base before failing. Forget every
           registration from this attempt before its image is freed. */
        ctx->num_m68klibs = libraries_before_init;
        m68k_log(ctx, "68k library %s: its init failed", name);
        return m68k_library_abandon(ctx, entry, r, M68K_REOPEN_BYTES);
    }
    if (!m68k_library_base_valid(ctx, base))
    {
        m68k_log(ctx, "68k library %s: its init returned 0x%lx, not a library in memory", name, (unsigned long)base);
        M68KEmu_HeapFree(ctx, r, M68K_REOPEN_BYTES);
        return 0;
    }

    known = m68k_library_find_base(ctx, base);
    if (known >= 0)
    {
        /* recorded by its init's AddLibrary(), with reopen code of its own */
        M68KEmu_HeapFree(ctx, r, M68K_REOPEN_BYTES);
        r = ctx->m68klibs[known].reopen;
    }
    else
    {
        m68k_reopen_write(ctx, r, base);
        if (!m68k_library_record(ctx, name, base, r))
        {
            m68k_log(ctx, "68k library %s: no room to record after init", name);
            M68KEmu_HeapFree(ctx, r, M68K_REOPEN_BYTES);
            return 0;
        }
    }
    ts->tail_pc = r;
    ts->tail_d0 = version;
    ts->tail_a0 = 0;
    if (ctx->trace_calls) bug("[m68kemu] m68klib: %s made by its init at base=0x%lx\n", name, (unsigned long)base);
    return base;
}

ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *ctx, const char *name, ULONG version)
{
    char path[256];
    BPTR fh;
    LONG fileSize;
    UBYTE *fileData;
    ULONG entry, base = 0, region = 0, total = 0;
    struct M68KTaskState *ts;
    /* The internal API keeps its full-width version parameter. */
    if (!name || !name[0] || version > 0xFFFFu) return 0;

    struct Process *me = (struct Process *)FindTask(NULL);
    APTR oldwin = me->pr_WindowPtr;
    /* Looking for the file and reading it are the loader's own business:
       the caller's IoErr() stays what it was, found or not, as when LDDemon
       loads a native library in its own process (rom/lddemon). The code of
       the library may still set it, as the caller's own code. */
    LONG oldErr = IoErr();

    /* A probe for an optional library must not raise a volume requester */
    me->pr_WindowPtr = (APTR)-1;

    /* Match rom/lddemon search for relative names (caller's current and
       program directories before system library locations), keeping the
       68k-specific system directories ahead of LIBS:; an explicit
       volume/assign path (containing ':') is probed directly only. */
    {
        static const char *const dirs[] = {
            "", "Libs/", "PROGDIR:", "PROGDIR:Libs/",
            "LIBS68K:", "SYS:Libs68k/", "LIBS:m68k/", "LIBS:"
        };
        BOOL has_volume = strchr(name, ':') != NULL;
        ULONG d, count = has_volume ? 1 : (ULONG)(sizeof(dirs) / sizeof(dirs[0]));

        fh = BNULL;
        for (d = 0; d < count && !fh; d++)
        {
            ULONG magic = 0;
            int n = has_volume
                ? snprintf(path, sizeof(path), "%s", name)
                : snprintf(path, sizeof(path), "%s%s", dirs[d], name);

            if (n < 0 || (size_t)n >= sizeof(path))
                continue;
            fh = Open(path, MODE_OLDFILE);
            /* only a hunk file: LIBS: also holds the native libraries */
            if (fh && (Read(fh, &magic, 4) != 4 || AROS_BE2LONG(magic) != 0x3F3))
            {
                Close(fh);
                fh = BNULL;
            }
        }
    }

    me->pr_WindowPtr = oldwin;

    if (!fh) { SetIoErr(oldErr); return 0; }

    Seek(fh, 0, OFFSET_END);
    fileSize = Seek(fh, 0, OFFSET_BEGINNING);
    if (fileSize <= 0) { Close(fh); SetIoErr(oldErr); return 0; }

    fileData = (UBYTE *)AllocMem(fileSize, MEMF_ANY);
    if (!fileData) { Close(fh); SetIoErr(oldErr); return 0; }

    if (Read(fh, fileData, fileSize) != fileSize)
    { FreeMem(fileData, fileSize); Close(fh); SetIoErr(oldErr); return 0; }
    Close(fh);
    SetIoErr(oldErr);

    /* Load hunks into containment. The loader describes the image it places
       in the fields that describe the running program. They are the
       program's again as soon as it returns, on every path out of here; the
       image of the library is known from here on by its entry point and by
       the chain of its hunks alone. */
    ULONG own_entry = ctx->entry_point, own_seg = ctx->seg_start;
    ULONG own_lo = ctx->load_lo, own_hi = ctx->load_hi;

    entry = M68KEmu_LoadHunksFromMemory(ctx, fileData, fileSize);
    FreeMem(fileData, fileSize);
    ctx->entry_point = own_entry;
    ctx->seg_start   = own_seg;
    ctx->load_lo     = own_lo;
    ctx->load_hi     = own_hi;

    if (!entry)
    {
        m68k_log(ctx, "68k library %s is not a usable hunk file", name);
        return 0;
    }

    /* Scan the hunks of the library for M68K_RTC_MATCHWORD (0x4AFC), in
       their order: the Resident can live in its data hunk. The hunks are
       taken from the image itself, as M68KEmu_LoadHunksFromMemory() chained
       them (at most 100), not from the span between the lowest and the
       highest one, which also holds whatever else lies between them. Only
       a Resident that is whole inside one hunk counts: its fields are read
       below. This is how LDInit() of rom/lddemon looks for the Resident of
       a native library: segment by segment, the first one that fits. */
    ULONG rt_addr = 0;
    {
        ULONG data = entry, size = 0, next = 0, hunks = 0;

        while (data && !rt_addr && hunks++ < 100 && M68KEmu_ImageHunk(ctx, data, &size, &next))
        {
            for (ULONG addr = (data + 1) & ~1u;
                 size >= M68K_SIZEOF_RESIDENT && addr - data <= size - M68K_SIZEOF_RESIDENT;
                 addr += 2)
            {
                /* Verify rt_MatchTag points back to itself */
                if (m68k_read16(ctx, addr) == M68K_RTC_MATCHWORD &&
                    m68k_read32(ctx, addr + M68K_RT_MATCHTAG) == addr)
                {
                    rt_addr = addr;
                    break;
                }
            }
            data = next;
        }
    }

    if (!rt_addr)
    {
        m68k_log(ctx, "68k library %s has no Resident tag", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }

    /* Read Resident struct fields */
    UBYTE rt_Flags   = ctx->mem[rt_addr + M68K_RT_FLAGS];
    UBYTE rt_Type    = ctx->mem[rt_addr + M68K_RT_TYPE];
    ULONG rt_Init    = m68k_read32(ctx, rt_addr + M68K_RT_INIT);

    if (ctx->trace_calls) bug("[m68kemu] m68klib: %s resident at 0x%lx flags=0x%x type=%d init=0x%lx\n",
        name, (unsigned long)rt_addr, rt_Flags, rt_Type, (unsigned long)rt_Init);

    if (!(rt_Flags & M68K_RTF_AUTOINIT))
        return m68k_library_manual(ctx, name, version, entry, rt_Init);

    if (!m68k_library_ensure_room(ctx))
    {
        m68k_log(ctx, "68k library %s: no room to record another 68k library", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }

    /* M68K_RTF_AUTOINIT: rt_Init points to init table:
       ULONG dataSize, APTR funcTable, APTR dataInit, APTR initFunc.
       Its four longwords have to lie in containment. */
    if (!m68k_in_mem(ctx, rt_Init, 16))
    {
        m68k_log(ctx, "68k library %s: its init table is outside memory", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }
    ULONG dataSize  = m68k_read32(ctx, rt_Init + M68K_AUTOINIT_DATASIZE);
    ULONG funcTable = m68k_read32(ctx, rt_Init + M68K_AUTOINIT_FUNCTABLE);
    ULONG dataInit  = m68k_read32(ctx, rt_Init + M68K_AUTOINIT_DATAINIT);
    ULONG initFunc  = m68k_read32(ctx, rt_Init + M68K_AUTOINIT_INITFUNC);

    if (ctx->trace_calls) bug("[m68kemu] m68klib: dataSize=%lu funcTable=0x%lx dataInit=0x%lx initFunc=0x%lx\n",
        (unsigned long)dataSize, (unsigned long)funcTable, (unsigned long)dataInit, (unsigned long)initFunc);

    if (!funcTable) return m68k_library_abandon(ctx, entry, 0, 0);

    /* Function table: absolute LONGs ending in -1, or - when it starts with
       the WORD -1 - WORD offsets from the table ending in -1. Every entry
       that counts has to lie in containment: a table that runs out of it
       before its end is not one. */
    if (!m68k_in_mem(ctx, funcTable, 2)) return m68k_library_abandon(ctx, entry, 0, 0);
    BOOL rel = m68k_read16(ctx, funcTable) == 0xFFFF;
    ULONG vectors = rel ? funcTable + 2 : funcTable;
    LONG counted = m68k_count_vectors(ctx, vectors, rel);
    if (counted < 0)
    {
        m68k_log(ctx, "68k library %s: its function table runs out of memory", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }
    UWORD numFuncs = (UWORD)(counted > M68K_MAX_VECTORS ? M68K_MAX_VECTORS : counted);

    if (numFuncs == 0) return m68k_library_abandon(ctx, entry, 0, 0);

    if (ctx->trace_calls) bug("[m68kemu] m68klib: %s has %d functions\n", name, numFuncs);

    /* Allocate library base with jump table.
       Jump table: numFuncs * 6 bytes (JMP abs.l = 4E F9 xx xx xx xx)
       at negative offsets from base.
       Base itself: dataSize bytes for the library data. */
    if (dataSize < M68K_SIZEOF_LIBRARY) dataSize = M68K_SIZEOF_LIBRARY;  /* minimum Library struct */
    ULONG jt_size = (ULONG)numFuncs * M68K_JT_SLOT_SIZE;
    /* The size is the file's. A base that cannot lie in containment is
       refused here, before the sum below can wrap and before anything is
       cleared with that size. */
    if (jt_size > ctx->mem_size || dataSize > ctx->mem_size - jt_size)
    {
        m68k_log(ctx, "68k library %s: a base of %lu bytes does not fit", name, (unsigned long)dataSize);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }
    total = jt_size + dataSize;
    region = M68KEmu_HeapAlloc(ctx, total, 0);
    if (!region) return m68k_library_abandon(ctx, entry, 0, 0);
    /* The base is cleared and written below without the accessors. Where
       the block lies is the heap's word, and the heap keeps its lists in
       memory that a 68k program can write: what is not a span of
       containment is not used, and not given back as if it were a block. */
    if (!m68k_in_mem(ctx, region, total))
    {
        m68k_log(ctx, "68k library %s: the heap gave a base outside memory", name);
        return m68k_library_abandon(ctx, entry, 0, 0);
    }

    base = region + jt_size;  /* base is after the jump table */

    /* Build jump table: JMP abs.l for each function */
    m68k_put_vectors(ctx, base, vectors, rel, funcTable, numFuncs);

    memset(ctx->mem + base, 0, dataSize);

    /* Library node: ln_Type, ln_Name, lib_Flags, lib_NegSize, lib_PosSize, lib_Version, lib_IdString */
    UBYTE rt_Version = ctx->mem[rt_addr + M68K_RT_VERSION];
    ULONG rt_Name = m68k_read32(ctx, rt_addr + M68K_RT_NAME);
    ctx->mem[base + 8] = NT_LIBRARY;
    m68k_write32(ctx, base + M68K_LIB_LNNAME, rt_Name);
    ctx->mem[base + 14] = LIBF_SUMUSED | LIBF_CHANGED;
    m68k_write16(ctx, base + 16, (UWORD)jt_size);
    m68k_write16(ctx, base + 18, (UWORD)dataSize);
    m68k_write16(ctx, base + M68K_LIB_VERSION, rt_Version);
    m68k_write32(ctx, base + 24, m68k_read32(ctx, rt_addr + 18));   /* lib_IdString = rt_IdString */

    if (dataInit && !m68k_init_struct(ctx, dataInit, base, dataSize))
    {
        m68k_log(ctx, "68k library %s: its init table is not usable", name);
        return m68k_library_abandon(ctx, entry, region, total);
    }

    /* As exec does, the library's init function runs, then its Open
       vector; both as 68k code when the program's OpenLibrary returns, and
       the result of Open is the OpenLibrary result. Preserve the caller's
       D2-D7/A2-A6 across both calls. Check the actual version after init,
       before Open. An initialized library remains reusable if the first
       version request is rejected. A later OpenLibrary calls only Open. */
    {
        static const UWORD first[] = {
            0x48e7, 0x3f3e,             /* movem.l d2-d7/a2-a6,-(sp) */
            0x4eb9, 0, 0,               /* jsr init */
            0x4a80,                     /* tst.l d0 */
            0x6716,                     /* beq.s done */
            0x2c40,                     /* movea.l d0,a6 */
            0x203c, 0, 0,               /* move.l #version,d0 */
            0xb06e, M68K_LIB_VERSION,    /* cmp.w lib_Version(a6),d0 */
            0x6206,                     /* bhi.s reject (unsigned) */
            0x4eae, 0xfffa,             /* jsr -6(a6) */
            0x6002,                     /* bra.s done */
            0x7000,                     /* reject: moveq #0,d0 */
            0x4cdf, 0x7cfc,             /* done: movem.l (sp)+,d2-d7/a2-a6 */
            0x4e75 };                   /* rts */
        ULONG code_size = sizeof(first) + M68K_REOPEN_BYTES;
        ULONG t = M68KEmu_HeapAlloc(ctx, code_size, 0), r;

        if (!t)
            return m68k_library_abandon(ctx, entry, region, total);
        r = t + sizeof(first);
        for (ULONG i = 0; i < sizeof(first) / sizeof(first[0]); i++)
            m68k_write16(ctx, t + 2 * i, first[i]);
        m68k_write32(ctx, t + 6, initFunc);
        m68k_write32(ctx, t + 18, version);
        m68k_reopen_write(ctx, r, base);
        if (!m68k_library_record(ctx, name, base, r))
        {
            m68k_log(ctx, "68k library %s: no room to record another 68k library", name);
            M68KEmu_HeapFree(ctx, t, code_size);
            return m68k_library_abandon(ctx, entry, region, total);
        }
        ts = m68k_ts(ctx);
        if (initFunc)
            ts->tail_pc = t;
        else
        {
            ts->tail_pc = r;
            ts->tail_d0 = version;
        }
        if (initFunc)
            ts->tail_d0 = base;
        ts->tail_a0 = initFunc ? ((entry - 4) >> 2) : 0;   /* A0: segList BPTR as InitResident() passes it */
    }

    if (ctx->trace_calls) bug("[m68kemu] m68klib: %s loaded at base=0x%lx (%d funcs)\n",
        name, (unsigned long)base, numFuncs);

    return base;
}

/* exec MakeFunctions() for 68k code: the jump table below target, from a
   table of addresses, or of WORD displacements from disp when disp is not
   0. The count slots written take count * 6 bytes. The result is what
   exec's MakeFunctions() returns: makefunctions.c measures from target to
   the slot below the last one written, (count + 1) * 6, 6 for an empty
   table. 0, with nothing written, when the table or the slots below target
   are not in containment. */
ULONG M68KEmu_MakeFunctions(struct M68KEmuContext *ctx, ULONG target, ULONG array, ULONG disp)
{
    LONG count = m68k_count_vectors(ctx, array, disp != 0);
    ULONG size;

    if (count < 0 || count > M68K_MAX_VECTORS)
    {
        m68k_log(ctx, "MakeFunctions: the function table at 0x%lx has no end in memory", (unsigned long)array);
        return 0;
    }
    size = (ULONG)count * M68K_JT_SLOT_SIZE;
    if (target < size || !m68k_in_mem(ctx, target - size, size))
    {
        m68k_log(ctx, "MakeFunctions: a jump table of %lu bytes below 0x%lx is outside memory",
                 (unsigned long)size, (unsigned long)target);
        return 0;
    }
    m68k_put_vectors(ctx, target, array, disp != 0, disp, count);
    m68k_engine_invalidate(ctx);
    return size + M68K_JT_SLOT_SIZE;
}

/* SumLibrary for a just-changed guest table. As in exec, keep CHANGED until
   checksumming is enabled and no other sum is in progress. Some guest tables
   have a final word without longword padding; sum it with zero padding. */
static void m68k_sum_changed_library(struct M68KEmuContext *ctx, ULONG lib, ULONG negsize)
{
    UBYTE *flags = ctx->mem + lib + M68K_LIB_FLAGS;
    ULONG sum = 0, pos = lib - negsize;

    if ((*flags & (LIBF_SUMUSED | LIBF_SUMMING)) != LIBF_SUMUSED)
        return;

    while (lib - pos >= 4)
    {
        sum += m68k_read32(ctx, pos);
        pos += 4;
    }
    if (pos != lib)
        sum += (ULONG)m68k_read16(ctx, pos) << 16;
    m68k_write32(ctx, lib + M68K_LIB_SUM, sum);
    *flags &= ~LIBF_CHANGED;
}

/* Preserve the native thunk behind its own callable 68k address. One A-line
   word per vector is allocated on first use and belongs to the context.
   The dispatcher recovers the original LVO from the word's address. */
static BOOL m68k_keep_original_thunks(struct M68KEmuContext *ctx, struct M68KFakeLibBase *lib)
{
    ULONG size = lib->num_vectors * 2u;
    ULONG start = M68KEmu_HeapAlloc(ctx, size, 0);

    if (!m68k_in_mem(ctx, start, size))
        return FALSE;
    for (ULONG pos = start; pos < start + size; pos += 2)
        m68k_write16(ctx, pos, M68K_OP_ALINE);
    lib->original_thunks = start;
    m68k_engine_invalidate_range(ctx, start, size);
    return TRUE;
}

/* Called with the program's lock held. Only its own guest vectors and
   library metadata are written. */
ULONG M68KEmu_SetFunction(struct M68KEmuContext *ctx, ULONG lib, LONG offset, ULONG function)
{
    struct M68KFakeLibBase *projected = NULL;
    ULONG distance = 0u - (ULONG)offset;
    ULONG negsize, slot, previous;
    UWORD opcode;

    if (offset >= 0 || distance % M68K_JT_SLOT_SIZE || !m68k_library_base_valid(ctx, lib))
        goto refused;
    for (UWORD i = 0; i < ctx->num_libs; i++)
    {
        if (ctx->libs[i].m68k_addr == lib)
        {
            projected = &ctx->libs[i];
            break;
        }
    }
    negsize = projected ? lib - projected->jt_start : m68k_read16(ctx, lib + M68K_LIB_NEGSIZE);
    if (distance > negsize || (negsize & 1) || negsize >= lib)
        goto refused;
    slot = lib - distance;
    if (ctx->low_guard && slot < M68KEMU_LIBBASE_REGION)
        goto refused;

    opcode = m68k_read16(ctx, slot);
    if (opcode != M68K_OP_JMP_ABS_L && !(projected && opcode == M68K_OP_ALINE))
        goto refused;

    Forbid();
    if (opcode == M68K_OP_ALINE)
    {
        if (!projected->original_thunks && !m68k_keep_original_thunks(ctx, projected))
        {
            Permit();
            goto refused;
        }
        previous = projected->original_thunks + (distance / M68K_JT_SLOT_SIZE - 1) * 2u;
    }
    else
        previous = m68k_read32(ctx, slot + 2);

    ctx->mem[lib + M68K_LIB_FLAGS] |= LIBF_CHANGED;
    m68k_write16(ctx, slot, M68K_OP_JMP_ABS_L);
    m68k_write32(ctx, slot + 2, function);
    m68k_engine_invalidate_range(ctx, slot, M68K_JT_SLOT_SIZE);
    m68k_sum_changed_library(ctx, lib, negsize);
    Permit();
    return previous;

refused:
    if (!ctx->setfunction_refused_said)
    {
        ctx->setfunction_refused_said = TRUE;
        m68k_log(ctx, "SetFunction: cannot patch offset %ld at library 0x%lx",
                 (long)offset, (unsigned long)lib);
    }
    return 0;
}

/* exec MakeLibrary() for 68k code. As exec does: the jump table, from a
   table of addresses or, when it starts with the WORD -1, of displacements
   from it; lib_NegSize, the table's size rounded up to a LONG, and
   lib_PosSize, dataSize; the InitStruct() table, when there is one; then
   the library's init, when there is one, with D0 the base, A0 segList and
   A6 SysBase, and what it returns is the result. Init runs as 68k code when
   the caller's call returns, and its RTS returns to the caller.
   The base and its jump table are one block of the program's heap, cleared,
   as AllocMem() from 68k code gives one: the library's Expunge gives it back
   with FreeMem() of lib_NegSize + lib_PosSize bytes at base - lib_NegSize.
   0 when the table is not in containment, when init is odd or not in
   containment (exec would jump there), when dataSize is smaller than a
   Library (exec would write past the block), when the heap has no block,
   or when the InitStruct() table does not fit in the base (exec would write
   past it); a block allocated already is given back then. */
ULONG M68KEmu_MakeLibrary(struct M68KEmuContext *ctx, ULONG funcInit, ULONG structInit, ULONG libInit,
                          ULONG dataSize, ULONG segList)
{
    ULONG vectors, negsize, total, region, base;
    LONG count;
    BOOL rel;

    if (!m68k_in_mem(ctx, funcInit, 2))
    {
        m68k_log(ctx, "MakeLibrary: the function table at 0x%lx is outside memory", (unsigned long)funcInit);
        return 0;
    }
    rel = m68k_read16(ctx, funcInit) == 0xFFFF;
    vectors = rel ? funcInit + 2 : funcInit;
    count = m68k_count_vectors(ctx, vectors, rel);
    if (count < 0 || count > M68K_MAX_VECTORS)
    {
        m68k_log(ctx, "MakeLibrary: the function table at 0x%lx has no end in memory", (unsigned long)funcInit);
        return 0;
    }
    if (libInit && ((libInit & 1) || !m68k_in_mem(ctx, libInit, 2)))
    {
        m68k_log(ctx, "MakeLibrary: the init at 0x%lx is not 68k code in memory", (unsigned long)libInit);
        return 0;
    }
    negsize = ((ULONG)count * M68K_JT_SLOT_SIZE + 3) & ~3u;
    /* lib_PosSize is a UWORD. A larger allocation could not be freed using
       the size published in the library header. */
    if (dataSize < M68K_SIZEOF_LIBRARY || dataSize > 0xFFFFu ||
        negsize > ctx->mem_size || dataSize > ctx->mem_size - negsize)
    {
        m68k_log(ctx, "MakeLibrary: a base of %lu bytes is not usable", (unsigned long)dataSize);
        return 0;
    }
    total = negsize + dataSize;
    region = M68KEmu_HeapAlloc(ctx, total, MEMF_PUBLIC | MEMF_CLEAR);
    if (!region)
        return 0;
    /* what is not a span of containment is not used, and not given back */
    if (!m68k_in_mem(ctx, region, total))
    {
        m68k_log(ctx, "MakeLibrary: the heap gave a base outside memory");
        return 0;
    }
    memset(ctx->mem + region, 0, total);
    base = region + negsize;

    m68k_put_vectors(ctx, base, vectors, rel, funcInit, count);
    m68k_engine_invalidate(ctx);       /* the jump table, kept or given back below */
    m68k_write16(ctx, base + M68K_LIB_NEGSIZE, (UWORD)negsize);
    m68k_write16(ctx, base + M68K_LIB_POSSIZE, (UWORD)dataSize);
    if (structInit && !m68k_init_struct(ctx, structInit, base, dataSize))
    {
        m68k_log(ctx, "MakeLibrary: the InitStruct() table at 0x%lx does not fit in the base", (unsigned long)structInit);
        M68KEmu_HeapFree(ctx, region, total);
        return 0;
    }

    if (libInit)
    {
        struct M68KTaskState *ts = m68k_ts(ctx);

        ts->tail_pc = libInit;
        ts->tail_d0 = base;
        ts->tail_a0 = segList;
        ts->tail_a6 = ctx->m68k_sysbase;
    }
    return base;
}

/* exec AddLibrary() for 68k code. As exec does, ln_Type becomes NT_LIBRARY
   and lib_Flags gets LIBF_CHANGED, which SumLibrary() clears again for a
   library with LIBF_SUMUSED (and not LIBF_SUMMING); lib_Sum is left as it is.
   The library stays in the program's memory and out of the native LibList:
   it is recorded by its ln_Name, as the loader records a 68k library, with
   reopen code of its own, so that a later OpenLibrary() of that name opens it
   through its Open vector. It is not linked into the program's own
   SysBase->LibList either. Not recorded: a library whose header or Open
   vector slot is not in containment, one whose name is not a string in
   containment that fits the
   record, one recorded already (by the loader or an earlier AddLibrary()),
   and any when the table has no unreserved room or the heap no reopen code.
   AddLibrary() is void; the result is the library, which exec leaves in D0
   for 68k callers (AROS_COMPAT_SETD0). */
ULONG M68KEmu_AddLibrary(struct M68KEmuContext *ctx, ULONG lib)
{
    char name[sizeof(ctx->m68klibs[0].name)];
    ULONG lname, len = 0, r;
    UWORD flags;

    if (!m68k_library_base_valid(ctx, lib))
    {
        m68k_log(ctx, "AddLibrary: 0x%lx is not a library in memory", (unsigned long)lib);
        return lib;
    }
    /* ln_Type (offset 8) beside ln_Pri; lib_Flags (14) beside lib_pad */
    m68k_write16(ctx, lib + 8, (UWORD)(NT_LIBRARY << 8) | (m68k_read16(ctx, lib + 8) & 0xFF));
    flags = m68k_read16(ctx, lib + 14) | (LIBF_CHANGED << 8);
    if ((flags & (LIBF_SUMUSED << 8)) && !(flags & (LIBF_SUMMING << 8)))
        flags &= ~(LIBF_CHANGED << 8);
    m68k_write16(ctx, lib + 14, flags);

    lname = m68k_read32(ctx, lib + M68K_LIB_LNNAME);
    while (len < sizeof(name) && m68k_in_mem(ctx, lname + len, 1) && (name[len] = ctx->mem[lname + len]))
        len++;
    if (!len || len >= sizeof(name) || !m68k_in_mem(ctx, lname + len, 1))
    {
        m68k_log(ctx, "AddLibrary: the library at 0x%lx has no usable name; it is not recorded", (unsigned long)lib);
        return lib;
    }
    if (m68k_library_find_base(ctx, lib) >= 0)
        return lib;
    if (!m68k_library_ensure_room(ctx) || !(r = m68k_reopen_alloc(ctx)))
    {
        m68k_log(ctx, "AddLibrary: no room to record %s", name);
        return lib;
    }
    m68k_reopen_write(ctx, r, lib);
    if (!m68k_library_record(ctx, name, lib, r))
        M68KEmu_HeapFree(ctx, r, M68K_REOPEN_BYTES);
    return lib;
}
