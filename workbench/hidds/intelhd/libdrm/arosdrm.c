/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.

    AROS DRM user-space interface.
    Implements basic DRM ioctls for modesetting and GEM buffer management.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <proto/exec.h>
#include <string.h>
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

#include <libdrm/arosdrm.h>
#include <libdrm/arosdrmmode.h>
#include <uapi/drm/i915_drm.h>
#include <uapi/drm/drm_mode.h>

/* Simple GEM buffer tracking */
#define MAX_GEM_HANDLES 16384

/* Full-table canary scan is a debug aid; it walks every GEM slot and is called
 * on pwrite/pread/UpdateRect/Show.  With 16384 slots it dominates context and
 * texture-upload startup (SDL2 tests appeared to hang).  Keep the per-BO guard
 * checks, disable the full scan. */
#define AROS_GEM_CANARY_ALL 0
#define NUM_MODES       32

/*
 * GEM backing-store canaries (diagnostic).
 *
 * Every emulated GEM buffer is allocated with a 32-byte guard band before and
 * after the payload, filled with fixed patterns. The bands are verified on
 * every ioctl and from the display copy paths (arosdrm_gem_check_all), so an
 * out-of-bounds write or underflow into a wastebasket buffer is caught and
 * attributed to the operation that just ran ("the wild writer").
 */
#define GEM_CANARY_SZ       32
#define GEM_CANARY_FRONT    0xA5A5A5A5UL
#define GEM_CANARY_BACK     0x5A5A5A5AUL

typedef struct
{
    uint32_t handle;
    ULONG    size;
    APTR     data;                 /* payload pointer (raw + GEM_CANARY_SZ) */
    APTR     raw;                  /* underlying AllocVec (payload + guards) */
    BOOL     used;
    unsigned long long offset64;   /* GPU-visible aperture offset of this buffer */
    ULONG    aperture_size;        /* page-aligned aperture window size (0 = none) */
    ULONG    aligned_size;         /* size rounded to a page (lazy window alloc) */
    BOOL     offset_valid;         /* offset64 has been assigned (real or synthetic) */
    ULONG    refcount;             /* GEM handle references (create/open) */
} gem_bo_entry;

static gem_bo_entry gem_handles[MAX_GEM_HANDLES];
static uint32_t next_handle = 1;

/* O(1) handle lookup: the GEM table is 16384 entries for Q2, but a linear scan
 * on every pwrite/pread/exec made SDL2 context startup appear to hang.
 * gem_hash values: 0 = empty, -1 = tombstone, otherwise slot+1. */
#define GEM_HASH_SIZE 32768
static int gem_hash[GEM_HASH_SIZE];
static int gem_free_slots[MAX_GEM_HANDLES];
static int gem_free_count;
static int gem_new_slot;

static void gem_hash_insert(uint32_t handle, int slot)
{
    uint32_t k = handle & (GEM_HASH_SIZE - 1);
    int first_free = -1;
    while (gem_hash[k] != 0) {
        if (gem_hash[k] < 0 && first_free < 0)
            first_free = (int)k;
        k = (k + 1) & (GEM_HASH_SIZE - 1);
    }
    gem_hash[first_free >= 0 ? (uint32_t)first_free : k] = slot + 1;
}

static void gem_hash_remove(uint32_t handle)
{
    uint32_t k = handle & (GEM_HASH_SIZE - 1);
    while (gem_hash[k] != 0) {
        if (gem_hash[k] > 0) {
            gem_bo_entry *e = &gem_handles[gem_hash[k] - 1];
            if (e->used && e->handle == handle) {
                gem_hash[k] = -1;
                return;
            }
        }
        k = (k + 1) & (GEM_HASH_SIZE - 1);
    }
}

/* Recently freed handles, to flag use-after-free at the ioctl boundary. */
#define GEM_FREED_RING  32
static struct { uint32_t handle; APTR data; } gem_freed_ring[GEM_FREED_RING];
static int gem_freed_idx = 0;

/*
 * GEM table serialisation.  The HIDD is a shared module and each GL window is
 * its own task: two windows allocate/free buffers concurrently from different
 * tasks.  The slot stack, handle counter, hash insert/remove and the GTT
 * aperture window list are not otherwise multi-task safe; a race there hands
 * two contexts the same slot/offset (mixed rendering) or corrupts the hash
 * (use-after-free / heap crash).
 */
static struct SignalSemaphore gem_table_lock;
static volatile int gem_table_lock_init;

static void gem_lock_get(void)
{
    if (!gem_table_lock_init)
    {
        Forbid();
        if (!gem_table_lock_init)
        {
            InitSemaphore(&gem_table_lock);
            gem_table_lock_init = 1;
        }
        Permit();
    }
    ObtainSemaphore(&gem_table_lock);
}

static void gem_lock_put(void)
{
    ReleaseSemaphore(&gem_table_lock);
}

/* Emulated graphics aperture: a monotonically increasing GTT offset is assigned
 * to each buffer on creation and never reclaimed (the sim has a "huge"
 * aperture). These offsets are what a real ring/GPU would address; the
 * interpreter still executes against the CPU backing store. */
static unsigned long long next_gtt_offset = 0x10000ULL;

/*
 * GTT (GPU-visible surfaces) state. The GTT page table maps GPU aperture
 * addresses to system-physical pages. Set up by the HIDD probe once MMIO (and
 * the upper-half-of-BAR0 page table mapping) is available.
 */
#define GTT_PAGE_SIZE       4096UL
#define GTT_PTE_PRESENT     0x1ULL      /* _PAGE_PRESENT */
#define GTT_PTE_RW          0x2ULL      /* _PAGE_RW */
#define GTT_PTE_WB          0x80ULL     /* _PAGE_PAT (WB LLCeLLC) */
#define GTT_PTE_UNCACHED    0x18ULL     /* _PAGE_PWT|_PAGE_PCD */
/*
 * Cache attribute for GEM PTEs. CPU-written buffers (compositor bitmaps) are
 * read by the GPU; with a WB PTE the GPU served the read from its own stale
 * cache and the copy wrote garbage. UNCACHED makes the GPU read memory
 * directly (matching the CPU's flushed writes). Toggle with -DGTT_PTE_WB=1.
 */
#ifndef GTT_PTE_USE_WB
/* Tried 1 (WB) to see if it would restore the older, faster 2D: it did NOT
 * (outlap_3d_76: full-frame UpdateRect still ~50M cyc). The GTT PTE attribute
 * does not govern the CPU's access to the framebuffer - that is the BAR2
 * aperture mapped by ioremap() (uncached), so the CPU copy stays ~50 cyc/byte.
 * Kept at 0 (UNCACHED) so the GPU does not read stale GEM. */
#define GTT_PTE_USE_WB 0
#endif
#define GTT_PTE_CACHE       (GTT_PTE_USE_WB ? GTT_PTE_WB : GTT_PTE_UNCACHED)

static APTR   gtt_table = NULL;         /* GTT page table (gsm) mapping */
static ULONG  gtt_table_size = 0;       /* bytes of page table mapped */
static ULONG  gtt_aperture_base = 0;    /* GPU aperture base (BAR2, informational) */
static ULONG  gtt_aperture_size = 0;    /* GPU aperture size in bytes */
static APTR   gtt_mmio = NULL;          /* MMIO mapping (for GTT invalidate) */
static unsigned long long gtt_next = 0; /* next free aperture offset */
static BOOL   gtt_mapped_any = FALSE;   /* any PTE actually written? */

/*
 * Sandy Bridge / Ivy Bridge / Haswell (Gen 6/7/7.5) still use the 32-bit Gen6
 * GGTT PTE format (one 32-bit entry per 4K page, physical address bits 38:12,
 * plus the high address bits folded into PTE bits 10:4). Broadwell and later
 * use the 64-bit Gen8 PTE. The page table lives in the upper half of the MMIO
 * BAR on all of them.
 */
static BOOL   gtt_pte32 = FALSE;
static ULONG  gtt_generation = 0;

#define GTT_PTE32_VALID       0x1UL
/*
 * Physical address high bits [38:32] are folded into PTE bits [10:4].
 * SNB/IVB use bits [11:4] (0xff0); Haswell moved the top address bit because
 * PTE bit 11 became a cacheability bit (0x7f0).
 */
#define GTT_PTE32_HIADDR(addr, gen) \
    ((ULONG)(((unsigned long long)(addr) >> 28) & (((gen) >= 70) ? 0x7f0 : 0xff0)))
/*
 * Gen6/7 (SNB/IVB) define the cacheability field in PTE bits 3:1 and 0 is NOT
 * a valid encoding (Haswell redefined bit 11 and treats 0 as uncached). A PTE
 * with 0 there can leave the display engine unable to fetch the scanout, which
 * shows up as a black screen right after the GTT is re-pointed. Use the
 * documented uncached encoding; CPU writes to scanout are flushed/streamed.
 */
#define GTT_PTE32_CACHE(gen) \
    (((gen) >= 70) ? 0UL : (1UL << 1))   /* GEN6_PTE_UNCACHED */

/* Reclaimable GTT aperture windows.  Offsets used to be bump-allocated and
 * never reused, so a long-running 3D client eventually ran the aperture (and
 * the ring/context GGTT addresses) past the 256 MB limit; the engine then
 * stopped and recovery could never succeed. */
#define GTT_FREE_MAX 1024
static struct { unsigned long long off, size; } gtt_free_list[GTT_FREE_MAX];
static int gtt_free_count;

static unsigned long long gtt_alloc_window(unsigned long long size)
{
    int i, best = -1;

    /* Best-fit: use the smallest hole that fits, so large contiguous holes
     * survive for big BOs (a 48 MB texture next to many small windows). */
    for (i = 0; i < gtt_free_count; i++)
        if (gtt_free_list[i].size >= size &&
            (best < 0 || gtt_free_list[i].size < gtt_free_list[best].size))
            best = i;

    if (best >= 0)
    {
        unsigned long long off = gtt_free_list[best].off;
        gtt_free_list[best].off += size;
        gtt_free_list[best].size -= size;
        if (gtt_free_list[best].size == 0)
            gtt_free_list[best] = gtt_free_list[--gtt_free_count];
        return off;
    }
    if (gtt_next + size <= gtt_aperture_size)
    {
        unsigned long long off = gtt_next;
        gtt_next += size;
        return off;
    }
    {
        static int _w = 0;
        if (!_w) { _w = 1;
            bug("[AROS DRM] GTT aperture EXHAUSTED: next=0x%llx size=0x%llx "
                "aperture=0x%lx\n", gtt_next, size, gtt_aperture_size);
        }
    }
    return 0;
}

static void gtt_release_window(unsigned long long off, unsigned long long size)
{
    int i, left = -1, right = -1;

    if (!off || !size || off < 16ULL * 1024 * 1024 ||
        off + size > gtt_aperture_size)
        return;

    for (i = 0; i < gtt_free_count; i++)
    {
        if (gtt_free_list[i].off + gtt_free_list[i].size == off)
            left = i;
        else if (off + size == gtt_free_list[i].off)
            right = i;
    }

    if (left < 0 && right < 0)
    {
        if (gtt_free_count < GTT_FREE_MAX)
        {
            gtt_free_list[gtt_free_count].off = off;
            gtt_free_list[gtt_free_count].size = size;
            gtt_free_count++;
        }
        return;
    }

    if (left >= 0)
    {
        /* Extend the left neighbour, then also absorb a right neighbour. */
        gtt_free_list[left].size += size;
        off = gtt_free_list[left].off;
        size = gtt_free_list[left].size;

        for (i = 0; i < gtt_free_count; i++)
        {
            if (i != left && gtt_free_list[i].off == off + size)
            {
                gtt_free_list[left].size += gtt_free_list[i].size;
                gtt_free_list[i] = gtt_free_list[--gtt_free_count];
                break;
            }
        }
    }
    else
    {
        /* Only a right neighbour: extend it backwards. */
        gtt_free_list[right].off = off;
        gtt_free_list[right].size += size;
    }
}

void arosdrm_gtt_init(APTR mmio, APTR table, ULONG table_size,
    ULONG aperture_base, ULONG aperture_size, ULONG generation)
{
    gtt_mmio = mmio;
    gtt_table = table;
    gtt_table_size = table_size;
    gtt_aperture_base = aperture_base;
    gtt_aperture_size = aperture_size;
    gtt_mapped_any = FALSE;
    gtt_generation = generation;
    /* Sandy Bridge (50) / Ivy Bridge (60) / Haswell (70) are the Gen6-style
     * 32-bit PTE platforms; Broadwell (75) and later use 64-bit Gen8 PTEs. */
    gtt_pte32 = (generation >= 50 && generation <= 70);

    /*
     * Leave the scanout region free. The BIOS GTT maps the display
     * framebuffer at aperture offset 0 (PLANE_SURF=0). Gen 50/60 additionally
     * use a reserved write-back scanout window at 16 MB, so reserve the first
     * 32 MB there; Gen 70 and later keep the offset-0 scanout and only need
     * the first 16 MB. Starting the GEM windows after that reservation
     * guarantees a GEM PTE write can never clobber a live scanout mapping.
     * The BAR2 aperture is 256 MB, so this still leaves ample space for GEM
     * buffers.
     */
    gtt_next = (generation >= 50 && generation <= 70) ?
               32ULL * 1024 * 1024 : 16ULL * 1024 * 1024;
    gtt_free_count = 0;

    bug("[AROS DRM] GTT init: gen=%lu pte=%lu-bit mmio=%p table=%p size=%lu "
        "aperture=0x%08lx/%lu\n",
        (unsigned long)generation, gtt_pte32 ? 32UL : 64UL,
        mmio, table, (unsigned long)table_size,
        (unsigned long)aperture_base, (unsigned long)aperture_size);
}

BOOL arosdrm_gtt_ready(void)
{
    return gtt_table && gtt_table_size && gtt_aperture_size;
}

unsigned long long arosdrm_gtt_read_pte(unsigned long long offset)
{
    ULONG index = (ULONG)(offset / GTT_PAGE_SIZE);
    ULONG stride = gtt_pte32 ? sizeof(ULONG) : sizeof(unsigned long long);

    if (!gtt_table)
        return 0;
    if ((index + 1) * (unsigned long long)stride > gtt_table_size)
        return 0;

    if (gtt_pte32)
        return *(ULONG *)((UBYTE *)gtt_table + index * stride);
    return *(unsigned long long *)((UBYTE *)gtt_table + index * stride);
}

static void gtt_write_pte(unsigned long long offset, unsigned long long pte)
{
    ULONG index = (ULONG)(offset / GTT_PAGE_SIZE);
    ULONG stride = gtt_pte32 ? sizeof(ULONG) : sizeof(unsigned long long);

    if (!gtt_table)
        return;
    if ((index + 1) * (unsigned long long)stride > gtt_table_size)
        return;

    if (gtt_pte32)
        *(ULONG *)((UBYTE *)gtt_table + index * stride) = (ULONG)pte;
    else
        *(unsigned long long *)((UBYTE *)gtt_table + index * stride) = pte;
}

/*
 * Encode one GTT PTE for the platform. Haswell needs the Gen6 32-bit layout
 * and its high-address folding; Gen8+ uses the 64-bit encoding.
 */
static unsigned long long gtt_encode_pte(IPTR phys)
{
    if (gtt_pte32)
        return (unsigned long long)((ULONG)(phys & 0xfffff000UL) |
                                    GTT_PTE32_HIADDR(phys, gtt_generation) |
                                    GTT_PTE32_CACHE(gtt_generation) |
                                    GTT_PTE32_VALID);
    return (unsigned long long)phys | GTT_PTE_PRESENT | GTT_PTE_RW | GTT_PTE_CACHE;
}

BOOL arosdrm_gtt_map(unsigned long long aperture_offset, IPTR phys, ULONG size)
{
    unsigned long long off, end;

    if (!size || (aperture_offset & (GTT_PAGE_SIZE - 1)) ||
        (phys & (GTT_PAGE_SIZE - 1)))
    {
        bug("[AROS DRM] gtt_map: BAD ALIGNMENT off=0x%llx phys=0x%lx size=%lu "
            "- PTE NOT written (engine cannot see the buffer)\n",
            aperture_offset, (unsigned long)phys, (unsigned long)size);
        return FALSE;
    }

    if (!gtt_aperture_size || aperture_offset + size > gtt_aperture_size)
        return FALSE;

    /* Expose the pages read/write. Gen8+ uses the WB-LLC 64-bit encoding;
     * Haswell uses the Gen6 32-bit encoding with uncached cacheability. The
     * CPU writes through the aperture are only used for the (still software)
     * exec path and for scanout. */
    off = aperture_offset;
    end = aperture_offset + size;
    for (; off < end; off += GTT_PAGE_SIZE, phys += GTT_PAGE_SIZE)
        gtt_write_pte(off, gtt_encode_pte(phys));

    gtt_mapped_any = TRUE;
    arosdrm_gtt_invalidate();

    D(bug("[AROS DRM] GTT map: off=0x%llx phys=0x%lx size=%lu\n",
        aperture_offset, (unsigned long)phys, (unsigned long)size));
    return TRUE;
}

void arosdrm_gtt_unmap(unsigned long long aperture_offset, ULONG size)
{
    unsigned long long off, end;

    if (!size || !gtt_aperture_size)
        return;
    if (aperture_offset + size > gtt_aperture_size)
        return;

    for (off = aperture_offset; off < aperture_offset + size;
         off += GTT_PAGE_SIZE)
        gtt_write_pte(off, 0);

    arosdrm_gtt_invalidate();

    D(bug("[AROS DRM] GTT unmap: off=0x%llx size=%lu\n",
        aperture_offset, (unsigned long)size));
}

/* Flush the GTT write-combining buffer: a posting read of the flush register
 * (GFX_FLSH_CNTL_GEN6 @ 0x101008) after an uncached write invalidates the GTT
 * TLBs. Uses the MMIO mapping passed to arosdrm_gtt_init(). */
/*
 * CLFLUSHOPT is a non-serializing writeback/invalidate and lets the flushing of
 * long exec-objects/texture ranges pipeline instead of one fully ordered flush
 * per cache line.  Probe CPUID leaf 7.0:EBX[23] with GCC's cpuid.h helpers,
 * which declare EBX as a proper asm operand.  (An earlier hand-written cpuid
 * sequence in this file corrupted RBX on the PIC x86_64 build and is why this
 * was disabled; the helper below is safe.)
 */
/* CLFLUSHOPT is used only for the bulk exec-object flush (gem_bo_flush); the
 * ring/seqno/PPGTT/display paths use plain CLFLUSH.  Probe CPUID leaf
 * 7.0:EBX[23] with GCC's cpuid.h helpers (safe EBX handling). */
int arosdrm_use_clflushopt = -1;

int arosdrm_clflushopt_supported(void)
{
#if defined(__x86_64__) || defined(__i386__)
    unsigned int eax, ebx, ecx, edx;

    if (__get_cpuid_max(0, NULL) >= 7)
    {
        __cpuid_count(7, 0, eax, ebx, ecx, edx);
        arosdrm_use_clflushopt = (ebx & (1u << 23)) ? 1 : 0;
    }
    else
        arosdrm_use_clflushopt = 0;
#else
    arosdrm_use_clflushopt = 0;
#endif
    return arosdrm_use_clflushopt;
}

void arosdrm_gtt_invalidate(void)
{
    volatile ULONG *reg;

    if (!gtt_mmio)
        return;
    reg = (volatile ULONG *)((UBYTE *)gtt_mmio + 0x101008); /* GFX_FLSH_CNTL_GEN6 */
    *reg = 1;                                               /* GFX_FLSH_CNTL_EN */
    (void)*reg;                                             /* posting read */
}

static gem_bo_entry *find_bo(uint32_t handle)
{
    uint32_t k = handle & (GEM_HASH_SIZE - 1);
    int n;
    for (n = 0; n < GEM_HASH_SIZE; n++) {
        int v = gem_hash[k];
        if (v == 0)
            return NULL;
        if (v > 0) {
            gem_bo_entry *e = &gem_handles[v - 1];
            if (e->used && e->handle == handle)
                return e;
        }
        k = (k + 1) & (GEM_HASH_SIZE - 1);
    }
    return NULL;
}

static void gem_canary_fill(gem_bo_entry *e)
{
    ULONG *f = (ULONG *)e->raw;
    ULONG *b = (ULONG *)((UBYTE *)e->data + e->size);
    int i;
    for (i = 0; i < GEM_CANARY_SZ / 4; i++)
    {
        f[i] = GEM_CANARY_FRONT;
        b[i] = GEM_CANARY_BACK;
    }
}

/* Returns TRUE if intact; logs the offending side on damage. */
static BOOL gem_canary_check(gem_bo_entry *e, const char *tag)
{
    ULONG *f = (ULONG *)e->raw;
    ULONG *b = (ULONG *)((UBYTE *)e->data + e->size);
    int i;

    for (i = 0; i < GEM_CANARY_SZ / 4; i++)
    {
        if (f[i] != GEM_CANARY_FRONT)
        {
            bug("[AROS DRM] *** CANARY FRONT (UNDERRUN) handle=%u data=%p "
                "raw=%p size=%u off=%d val=0x%08lx tag=%s\n",
                e->handle, e->data, e->raw, (unsigned)e->size, i, f[i], tag);
            return FALSE;
        }
        if (b[i] != GEM_CANARY_BACK)
        {
            bug("[AROS DRM] *** CANARY BACK (OVERRUN) handle=%u data=%p "
                "raw=%p size=%u off=%d val=0x%08lx tag=%s\n",
                e->handle, e->data, e->raw, (unsigned)e->size, i, b[i], tag);
            return FALSE;
        }
    }
    return TRUE;
}

static uint32_t alloc_bo(ULONG size)
{
    int slot;
    gem_bo_entry *entry = NULL;
    unsigned long long aligned;

    gem_lock_get();

    if (gem_free_count > 0)
        slot = gem_free_slots[--gem_free_count];
    else if (gem_new_slot < MAX_GEM_HANDLES)
        slot = gem_new_slot++;
    else
        slot = -1;

    if (slot >= 0)
        entry = &gem_handles[slot];

    if (!entry)
    {
        static int _warned = 0;
        if (!_warned) { _warned = 1;
            bug("[AROS DRM] GEM handle table FULL (%d BOs)\n", MAX_GEM_HANDLES);
        }
        gem_lock_put();
        return 0;
    }

    /*
     * The payload must be PAGE-ALIGNED: arosdrm_gtt_map() maps it into the GTT
     * as GPU-visible physical pages and rejects unaligned addresses, so an
     * unaligned payload silently never gets a GTT PTE and the engine cannot
     * read or write the buffer. Allocate extra room and align the payload up
     * to a 4K boundary (the front canary still lives at entry->raw).
     */
    entry->raw = AllocVec(size + 2 * GEM_CANARY_SZ + 4096, MEMF_CLEAR);
    if (!entry->raw)
    {
        gem_lock_put();
        return 0;
    }
    entry->data = (APTR)(((IPTR)entry->raw + GEM_CANARY_SZ + 4095) & ~(IPTR)4095);
    entry->size = size;
    gem_canary_fill(entry);

    entry->handle = next_handle++;
    entry->used = TRUE;
    gem_hash_insert(entry->handle, (int)(entry - gem_handles));

    aligned = (size + 4095ULL) & ~4095ULL;

    /*
     * GTT aperture windows are allocated lazily: only buffers used as GGTT
     * addresses (ring/HWS/seqno/context, cursor, 2D batch) need one.  Mesa
     * iris buffers are referenced through their softpin PPGTT VAs, so eagerly
     * giving every GEM buffer a 256 MB-aperture window wasted the aperture and
     * fragmented/exhausted it for texture-heavy apps (seen as "GTT aperture
     * EXHAUSTED" and a BO falling back to a synthetic address).
     * arosdrm_get_bo_offset() (called by the AROS libdrm wrapper right after
     * GEM_CREATE) allocates the window for the buffers that need it.
     */
    entry->offset64 = 0;
    entry->aperture_size = 0;
    entry->aligned_size = (ULONG)aligned;
    entry->refcount = 1;

    D(bug("[AROS DRM] GEM alloc h=%u data=%p raw=%p size=%u\n",
        entry->handle, entry->data, entry->raw, (unsigned)size));

    gem_lock_put();
    return entry->handle;
}

static void free_bo(uint32_t handle)
{
    gem_bo_entry *entry;

    gem_lock_get();
    entry = find_bo(handle);
    if (entry && entry->refcount > 1)
    {
        entry->refcount--;
        gem_lock_put();
        return;
    }
    if (entry)
    {
        gem_canary_check(entry, "free");
        D(bug("[AROS DRM] GEM free  h=%u data=%p raw=%p size=%u\n",
            entry->handle, entry->data, entry->raw, (unsigned)entry->size));
        gem_freed_ring[gem_freed_idx].handle = entry->handle;
        gem_freed_ring[gem_freed_idx].data = entry->data;
        gem_freed_idx = (gem_freed_idx + 1) % GEM_FREED_RING;

        /* Return the aperture window for reuse.  Do NOT clear the GTT PTEs
         * here: arosdrm_gtt_unmap() pokes GT register 0x101008 without
         * forcewake, and freeing hundreds of BOs at app exit then stalls the
         * bus / hard-locks the machine.  The PTEs are overwritten (and
         * invalidated once) when the window is mapped to its next BO. */
        if (entry->aperture_size)
        {
            gtt_release_window(entry->offset64, entry->aperture_size);
        }

        FreeVec(entry->raw);
        gem_hash_remove(entry->handle);
        if (gem_free_count < MAX_GEM_HANDLES)
            gem_free_slots[gem_free_count++] = (int)(entry - gem_handles);
        entry->raw = NULL;
        entry->data = NULL;
        entry->size = 0;
        entry->offset64 = 0;
        entry->aperture_size = 0;
        entry->aligned_size = 0;
        entry->offset_valid = 0;
        entry->refcount = 0;
        entry->used = FALSE;
    }
    gem_lock_put();
}

/*
 * Write back the CPU cache lines of a GEM backing store so the GPU (which reads
 * it through an uncached PTE) sees the latest contents.  Mesa's iris maps BOs
 * persistently and writes them directly, so the exec path still has to flush
 * every submitted object; this helper is shared by SW_FINISH and the exec path.
 */
static void gem_bo_flush(gem_bo_entry *e)
{
    ULONG off;

    if (!e || !e->data || !e->size)
        return;
    for (off = 0; off < e->size; off += 64)
        arosdrm_clflush_stream((char *)e->data + off);
}

/* Did this handle get freed recently? (use-after-free probe) */
static BOOL gem_was_freed(uint32_t handle)
{
    int i;
    for (i = 0; i < GEM_FREED_RING; i++)
        if (gem_freed_ring[i].handle == handle && gem_freed_ring[i].data)
            return TRUE;
    return FALSE;
}

void arosdrm_gem_check_all(const char *tag)
{
#if !AROS_GEM_CANARY_ALL
    (void)tag;
    return;
#else
    int i;
    for (i = 0; i < MAX_GEM_HANDLES; i++)
        if (gem_handles[i].used)
            gem_canary_check(&gem_handles[i], tag);
#endif
}

unsigned long long arosdrm_get_bo_offset(uint32_t handle)
{
    gem_bo_entry *entry;
    unsigned long long aligned;

    gem_lock_get();
    entry = find_bo(handle);

    if (!entry)
    {
        gem_lock_put();
        return 0;
    }
    if (entry->offset_valid)
    {
        unsigned long long off = entry->offset64;
        gem_lock_put();
        return off;
    }

    aligned = entry->aligned_size ? entry->aligned_size
                                  : ((entry->size + 4095ULL) & ~4095ULL);

    if (arosdrm_gtt_ready())
    {
        unsigned long long off = gtt_alloc_window(aligned);
        if (off)
        {
            entry->offset64 = off;
            entry->aperture_size = (ULONG)aligned;
            entry->offset_valid = TRUE;
            arosdrm_gtt_map(entry->offset64, (IPTR)entry->data, entry->size);
            gem_lock_put();
            return off;
        }
        /* Aperture exhausted: fall back to a synthetic offset (the software
         * interpreter still works; the GPU could not reference this buffer). */
    }
    entry->offset64 = next_gtt_offset;
    next_gtt_offset += aligned;
    entry->offset_valid = TRUE;
    gem_lock_put();
    return entry->offset64;
}

static BOOL drm_batch_wide = FALSE;   /* batches use two-dword (64-bit) addrs */

void arosdrm_set_batch_wide(BOOL wide)
{
    drm_batch_wide = wide ? TRUE : FALSE;
    D(bug("[AROS DRM] batch address width: %s\n", drm_batch_wide ? "64-bit" : "32-bit"));
}

/* Real hardware submission hook (registered by the HIDD). When set, EXECBUFFER2
 * runs the batch on the GPU ring instead of the software interpreter. */
static arosdrm_gpu_submit_fn gpu_submit_fn = NULL;
static void *gpu_submit_ctx = NULL;

static arosdrm_ppgtt_map_fn ppgtt_map_fn = NULL;
static void *ppgtt_map_ctx = NULL;
/* Execution lock registered by the HIDD (see arosdrm.h). */
static arosdrm_exec_lock_fn exec_lock_fn = NULL;
static arosdrm_exec_lock_fn exec_unlock_fn = NULL;
static void *exec_lock_ctx = NULL;
static arosdrm_ctx_destroy_fn ctx_destroy_fn = NULL;
static void *ctx_destroy_ctx = NULL;

void arosdrm_set_ctx_destroy(arosdrm_ctx_destroy_fn fn, void *ctx)
{
    ctx_destroy_fn = fn;
    ctx_destroy_ctx = ctx;
    bug("[AROS DRM] context-destroy hook %s\n", fn ? "registered" : "cleared");
}

void arosdrm_set_exec_lock(arosdrm_exec_lock_fn lock,
                           arosdrm_exec_lock_fn unlock, void *ctx)
{
    exec_lock_fn = lock;
    exec_unlock_fn = unlock;
    exec_lock_ctx = ctx;
    bug("[AROS DRM] exec lock %s\n", lock ? "registered" : "cleared");
}

static void arosd_exec_lock(void)
{
    if (exec_lock_fn)
        exec_lock_fn(exec_lock_ctx);
}

static void arosd_exec_unlock(void)
{
    if (exec_unlock_fn)
        exec_unlock_fn(exec_lock_ctx);
}

void arosdrm_set_gpu_submit(arosdrm_gpu_submit_fn fn, void *ctx)
{
    gpu_submit_fn = fn;
    gpu_submit_ctx = ctx;
    bug("[AROS DRM] GPU submit hook %s\n", fn ? "registered" : "cleared");
}

void arosdrm_set_ppgtt_map(arosdrm_ppgtt_map_fn fn, void *ctx)
{
    ppgtt_map_fn = fn;
    ppgtt_map_ctx = ctx;
    bug("[AROS DRM] PPGTT map hook %s\n", fn ? "registered" : "cleared");
}

/*
 * Map a buffer into the context page tables at its softpin VA.  Used for
 * driver-private BOs that the GPU references without putting them in the
 * exec-object list (notably the iris shader scratch BO): on Linux every GEM
 * BO has a VMA, but here only exec objects get one, so such a BO would fault
 * the GPU.
 */
void *arosdrm_alloc_private(ULONG size, uint32_t *handle)
{
    uint32_t h = alloc_bo(size);
    gem_bo_entry *e;
    if (handle)
        *handle = h;
    if (!h)
        return NULL;
    e = find_bo(h);
    return e ? e->data : NULL;
}

void arosdrm_free_private(uint32_t handle)
{
    free_bo(handle);
}

void arosdrm_bo_map_ppgtt_ctx(uint32_t handle, unsigned long long va,
    unsigned long long size, int hw_ctx_id)
{
    gem_bo_entry *e = find_bo(handle);
    if (e && e->data && ppgtt_map_fn && va && size)
    {
        static int _ml;
        BOOL trace = (_ml < 8);
        if (trace) { _ml++; bug("[AROS DRM] private ppgtt map h=%u ctx=%d va=0x%llx size=%llu\n",
            handle, hw_ctx_id, va, size); }
        arosd_exec_lock();
        ppgtt_map_fn(ppgtt_map_ctx, hw_ctx_id, va,
                     (unsigned long long)(IPTR)e->data, size);
        arosd_exec_unlock();
        if (trace) bug("[AROS DRM] private ppgtt map done h=%u\n", handle);
    }
}

void arosdrm_bo_map_ppgtt(uint32_t handle, unsigned long long va,
    unsigned long long size)
{
    arosdrm_bo_map_ppgtt_ctx(handle, va, size, 1);
}

/*
 * i915 device parameters for the Mesa iris uAPI surface (Stage 4). The HIDD
 * probe calls arosdrm_set_device_id() once so I915_GETPARAM returns the real
 * chipset id / generation. The reference machines are Gen9 GT2 (1 slice,
 * 3 subslices, 24 EUs, 24 MHz-ish CS timestamp), which is the default here.
 */
static int g_pci_device_id = 0;
static int g_generation = 0;
static unsigned int g_next_ctx_id = 1;

void arosdrm_set_device_id(int pci_id, int generation)
{
    g_pci_device_id = pci_id;
    g_generation = generation;
    bug("[AROS DRM] device id 0x%04x, gen %d\n", pci_id, generation);
}

/* One-shot dump of the GETPARAM values iris reads at screen-create, so a boot
 * log can confirm the uAPI surface without Mesa. */
void arosdrm_dump_params(void)
{
    struct drm_i915_gem_get_aperture ap;
    memset(&ap, 0, sizeof(ap));
    drmIoctl(0, DRM_IOCTL_I915_GEM_GET_APERTURE, &ap);
    bug("[AROS DRM] uAPI: pci=0x%04x gen=%d ctx_isolation=1 no_reloc=1 "
        "handle_lut=1 batch_first=1 fence_array=1 subslices=3 eu=24 slm=0x7 "
        "aperture=%luMB\n",
        g_pci_device_id, g_generation,
        (unsigned long)(ap.aper_size >> 20));
}

/*
 * Software GPU: executes the BLT batch buffers emitted by intel_batch.c.
 *
 * The emulated "i915 kernel" has no command ring, so an execbuffer2 request is
 * executed synchronously here: the batch's relocations are resolved to the CPU
 * address of each target GEM backing store and the XY_*_BLT commands are
 * interpreted against those buffers. This is what lets the GPU-accelerated
 * driver path (intel_batch.c: XY_COLOR_BLT / XY_SRC_COPY_BLT) actually produce
 * pixels instead of permanently falling back to CPU rendering.
 *
 * Contract with drm_intel_bo_mrb_exec(): objects[0] is the batch buffer, the
 * objects it references follow it.
 */

/* Command encoding, matching xf86-video-intel i830_reg.h / intel_batch.c */
#define I915_2D_OP                  (2 << 29)
#define I915_2D_OP_MASK             (7 << 29)
#define I915_2D_OPCODE_MASK         (0x1FC00000)
#define XY_COLOR_BLT_OP             (0x50 << 22)
#define XY_SRC_COPY_BLT_OP          (0x53 << 22)

#define MI_BATCH_BUFFER_END         (0xA << 23)
#define MI_FLUSH_OP                 (0x04 << 23)
#define MI_FLUSH_DW_OP              (0x26 << 23)

#define BLT_FORMAT_8BPP             3
#define BLT_FORMAT_16BPP            1
#define BLT_FORMAT_32BPP            0

/*
 * Bytes per pixel from the real XY_*_BLT DWord1, whose depth field is in bits
 * 25:24 (xf86-video-intel: 8bpp=0, 16bpp=1, 32bpp=3). DWord1 also carries the
 * destination pitch in bits 15:0.
 */
static ULONG blt_bytes_per_pixel(ULONG dword1)
{
    switch ((dword1 >> 24) & 0x3)
    {
    case 1:  return 2;   /* 16bpp */
    case 3:  return 4;   /* 32bpp */
    case 0:  return 1;   /* 8bpp  */
    default: return 4;
    }
}

/* One-line probe of a full-width screen write: read the pixel values at the
 * left, middle and right of the last written row so we can see whether the
 * right side of the displayed framebuffer ever turns black on screen. */
static void probe_screen_row(APTR base, ULONG pitch, ULONG bpp, LONG relrow,
    LONG width)
{
#if DEBUG
    APTR row = (APTR)((IPTR)base + (unsigned long)relrow * pitch);
    ULONG left, mid, right;

    if (width < 3 || !row)
        return;
    left  = *(volatile ULONG *)row;
    mid   = *(volatile ULONG *)(row + (width / 2) * bpp);
    right = *(volatile ULONG *)(row + (width - 1) * bpp);
    D(bug("[AROS DRM] PROBE row=%ld w=%ld x0=0x%x xmid=0x%x xend=0x%x\n",
        (long)relrow, (long)width, left, mid, right));
#endif
}

/* XY_COLOR_BLT: solid fill into a GEM buffer */
static void blt_fill(ULONG bpp, ULONG destpitch,
    LONG x0, LONG y0, LONG x1, LONG y1, ULONG color, APTR destbase,
    gem_bo_entry *dest_entry)
{
    LONG w = x1 - x0 + 1;
    LONG h = y1 - y0 + 1;
    IPTR ground;
    LONG y, x;

    if (w <= 0 || h <= 0)
        return;

    /* Never write past the destination backing store (defensive: the HIDD
     * already clamps to the logical bitmap size, but a malformed or stale
     * batch must not corrupt neighbouring buffers). */
    ground = (IPTR)dest_entry->data + dest_entry->size;

    for (y = 0; y < h; y++)
    {
        APTR row = (APTR)((IPTR)destbase + (y0 + y) * destpitch + x0 * bpp);
        IPTR avail;
        LONG cols;

        /* Negative source coordinates would compute an address *before* the
         * BO.  Writing there corrupts the allocator's guard band and, for a
         * large negative offset, unrelated heap memory.  Skip such rows. */
        if ((IPTR)row < (IPTR)dest_entry->data)
            continue;
        if ((IPTR)row >= ground)
            break;

        avail = ground - (IPTR)row;
        cols = (LONG)(avail / bpp);
        if (cols <= 0)
            break;
        if (cols > w)
            cols = w;

        switch (bpp)
        {
        case 1:
            memset(row, (UBYTE)color, (size_t)cols);
            break;
        case 2:
            for (x = 0; x < cols; x++)
                ((UWORD *)row)[x] = (UWORD)color;
            break;
        default:
            for (x = 0; x < cols; x++)
                ((ULONG *)row)[x] = color;
            break;
        }
    }
}

/* XY_SRC_COPY_BLT: copy between two GEM buffers (same bpp). srcbase/dstbase are
 * the BO bases; sx/sy and dx/dy are the absolute source/destination rect
 * positions (the real hardware BLT carries the rect, not a base offset). */
static void blt_src_copy(gem_bo_entry *src_entry, gem_bo_entry *dst_entry,
    ULONG bpp, ULONG srcpitch, ULONG dstpitch, LONG sx, LONG sy, LONG dx, LONG dy,
    LONG width, LONG height, APTR srcbase, APTR dstbase)
{
    LONG y, ystart, yend, ystep;
    BOOL overlap;

    if (width <= 0 || height <= 0)
        return;

    /* Same backing store -> possible overlap. Iterate rows in the direction
     * that preserves the not-yet-read source rows (same rule as the HIDD CPU
     * fallback); memmove arbitrates horizontal overlap within a row. */
    overlap = ((IPTR)src_entry->data == (IPTR)dst_entry->data);

    if (overlap && (sy < dy || (sy == dy && sx < dx)))
    {
        ystart = height - 1;
        yend = -1;
        ystep = -1;
    }
    else
    {
        ystart = 0;
        yend = height;
        ystep = 1;
    }

    for (y = ystart; y != yend; y += ystep)
    {
        APTR srcrow = (APTR)((IPTR)srcbase + (sy + y) * srcpitch + sx * bpp);
        APTR dstrow = (APTR)((IPTR)dstbase + (dy + y) * dstpitch + dx * bpp);
        LONG cols = width;
        IPTR sground, dground;

        /* Defensive: truncate the run to the actual backing stores so a
         * stale/overlapping rect cannot read or write out of bounds. */
        sground = (IPTR)src_entry->data + src_entry->size;
        dground = (IPTR)dst_entry->data + dst_entry->size;
        if ((IPTR)srcrow < (IPTR)src_entry->data ||
            (IPTR)dstrow < (IPTR)dst_entry->data)
            continue;
        if ((IPTR)srcrow >= sground || (IPTR)dstrow >= dground)
            break;

        if ((LONG)((sground - (IPTR)srcrow) / bpp) < cols)
            cols = (LONG)((sground - (IPTR)srcrow) / bpp);
        if ((LONG)((dground - (IPTR)dstrow) / bpp) < cols)
            cols = (LONG)((dground - (IPTR)dstrow) / bpp);
        if (cols <= 0)
            break;

        if (overlap)
            memmove(dstrow, srcrow, (size_t)cols * bpp);
        else
            CopyMem(srcrow, dstrow, cols * bpp);
    }
}

/*
 * Resolve the batch's relocations to the CPU addresses of the target backing
 * stores, then walk the batch executing each BLT command until MI_BATCH_BUFFER_END.
 * Returns 0 on success, -1 if the batch cannot be executed (caller then falls
 * back to CPU rendering via carddata->batch.force_fallback).
 */
static int exec_batch(struct drm_i915_gem_exec_object2 *objects,
    int nobjects, ULONG start_offset, ULONG batch_len)
{
    gem_bo_entry *batch_bo;
    struct drm_i915_gem_relocation_entry *relocs;
    struct drm_i915_gem_exec_object2 *batch_obj = &objects[0];
    ULONG *b;
    ULONG ndwords, start, pos, end, i;
    APTR *addr_map = NULL;
    gem_bo_entry **entry_map = NULL;
    int ret = 0;

    if (nobjects < 1)
        return -1;

    batch_bo = find_bo(batch_obj->handle);
    if (!batch_bo || !batch_bo->data)
        return -1;

    b = (ULONG *)batch_bo->data;
    ndwords = batch_bo->size / 4;
    start = start_offset / 4;
    end = (start_offset + batch_len) / 4;
    if (end > ndwords)
        end = ndwords;
    pos = start;
    if (pos >= end)
        return 0;

    /* Resolve relocations: batch dword index -> target backing address (+delta)
     * and -> the target GEM entry (for bounds checking). Both maps are indexed
     * relative to the batch start so the exec loop can look up an address slot
     * by (slot_index - start). Only the batch carries relocations here. */
    if (batch_obj->relocation_count && batch_obj->relocs_ptr)
    {
        relocs = (struct drm_i915_gem_relocation_entry *)
                 (unsigned long)batch_obj->relocs_ptr;

        addr_map = (APTR *)AllocVec(sizeof(APTR) * (end - pos), MEMF_CLEAR);
        entry_map = (gem_bo_entry **)AllocVec(
            sizeof(gem_bo_entry *) * (end - pos), MEMF_CLEAR);
        if (!addr_map || !entry_map)
        {
            if (addr_map)
                FreeVec(addr_map);
            if (entry_map)
                FreeVec(entry_map);
            return -1;
        }

        for (i = 0; i < batch_obj->relocation_count; i++)
        {
            ULONG dindex = (ULONG)(relocs[i].offset / 4);
            gem_bo_entry *target;

            if (dindex < pos || dindex >= end)
                continue;

            target = find_bo(relocs[i].target_handle);
            if (!target || !target->data)
            {
                FreeVec(addr_map);
                FreeVec(entry_map);
                return -1;
            }

            entry_map[dindex - pos] = target;
            addr_map[dindex - pos] = (APTR)((IPTR)target->data + relocs[i].delta);

            D(bug("[AROS DRM] exec: reloc dword=%u -> %p (delta=%u)\n",
                (unsigned int)dindex, addr_map[dindex - pos],
                (unsigned int)relocs[i].delta));
        }
    }

    while (pos < end)
    {
        ULONG cmd = b[pos];
        ULONG opcode = cmd & I915_2D_OPCODE_MASK;

        if (cmd == 0) /* MI_NOOP */
        {
            pos++;
            continue;
        }

        if (cmd == MI_BATCH_BUFFER_END)
            break;

        if ((cmd & 0xFF000000) == MI_FLUSH_DW_OP) /* MI_FLUSH_DW (gen6+) */
        {
            pos += 4;
            continue;
        }

        if ((cmd & 0xFF000000) == MI_FLUSH_OP) /* MI_FLUSH (gen2-4) */
        {
            pos += 1;
            continue;
        }

        if ((cmd & I915_2D_OP_MASK) == I915_2D_OP)
        {
            if (opcode == XY_COLOR_BLT_OP)
            {
                ULONG bpp;
                LONG x0, y0, x1, y1;
                APTR destbase;
                ULONG pitch;

                /* Real XY_COLOR_BLT: cmd, BR13|pitch, (y1,x1), (y2,x2), dest,
                 * color (6 dwords; +1 for a 64-bit dest on gen10+). */
                if (pos + (drm_batch_wide ? 7 : 6) > end)
                {
                    ret = -1;
                    break;
                }

                bpp = blt_bytes_per_pixel(b[pos + 1]);
                y0  = (b[pos + 2] >> 16) & 0xFFFF;
                x0  =  b[pos + 2]        & 0xFFFF;
                y1  = (b[pos + 3] >> 16) & 0xFFFF;
                x1  =  b[pos + 3]        & 0xFFFF;
                pitch = b[pos + 1] & 0xFFFF;

                destbase = addr_map ? addr_map[(pos + 4) - start] : NULL;
                if (!destbase)
                {
                    /* No relocation -> cannot address the surface */
                    ret = -1;
                    break;
                }

                D(bug("[AROS DRM] exec: XY_COLOR_BLT %dx%d@(%d,%d) "
                    "bpp=%u pitch=%u dst=%p color=0x%x\n",
                    (int)(x1 - x0 + 1), (int)(y1 - y0 + 1), (int)x0, (int)y0,
                    (unsigned int)bpp, (unsigned int)pitch, destbase,
                    (unsigned int)b[pos + (drm_batch_wide ? 6 : 5)]));

                /* Anomaly: fill region beyond the destination buffer */
                {
#if DEBUG
                    gem_bo_entry *dentrp = entry_map[(pos + 4) - start];
                    ULONG need = (y0 * pitch + x0 * bpp) + (y1 - y0 + 1) * pitch;

                    if (need > dentrp->size)
                        bug("[AROS DRM] ANOM fill range: req=%u size=%u "
                            "%dx%d@(%d,%d) pit=%u\n",
                            need, (unsigned int)dentrp->size,
                            (int)(x1 - x0 + 1), (int)(y1 - y0 + 1),
                            (int)x0, (int)y0, (unsigned int)pitch);
#endif
                }

                /* X2/Y2 are EXCLUSIVE per the PRM; blt_fill wants inclusive. */
                blt_fill(bpp, pitch, x0, y0, x1 - 1, y1 - 1,
                    b[pos + (drm_batch_wide ? 6 : 5)], destbase,
                    entry_map[(pos + 4) - start]);
                if (pitch >= 4096 && (x1 - x0 + 1) >= 512)
                    probe_screen_row(destbase, pitch, bpp, y1 - y0, x1 - x0 + 1);
                pos += drm_batch_wide ? 7 : 6;
                continue;
            }
            else if (opcode == XY_SRC_COPY_BLT_OP)
            {
                ULONG bpp;
                LONG sx, sy, dx, dy, dx1, dy1;
                APTR srcbase, dstbase;
                ULONG srcpitch, dstpitch;

                /* Real XY_SRC_COPY_BLT: cmd, BR13|dst_pitch, (dst_y1,dst_x1),
                 * (dst_y2,dst_x2), dst addr, (src_y1,src_x1), src_pitch,
                 * src addr (8 dwords; +1 per 64-bit address on gen10+). */
                if (pos + (drm_batch_wide ? 10 : 8) > end)
                {
                    ret = -1;
                    break;
                }

                bpp = blt_bytes_per_pixel(b[pos + 1]);
                dy  = (b[pos + 2] >> 16) & 0xFFFF;
                dx  =  b[pos + 2]        & 0xFFFF;
                dy1 = (b[pos + 3] >> 16) & 0xFFFF;
                dx1 =  b[pos + 3]        & 0xFFFF;
                dstpitch = b[pos + 1] & 0xFFFF;

                dstbase = addr_map ? addr_map[(pos + 4) - start] : NULL;

                sy = (b[pos + 5] >> 16) & 0xFFFF;
                sx =  b[pos + 5]        & 0xFFFF;
                srcpitch = b[pos + 6] & 0xFFFF;
                srcbase = addr_map ? addr_map[(pos + (drm_batch_wide ? 8 : 7)) - start] : NULL;
                if (!srcbase || !dstbase)
                {
                    ret = -1;
                    break;
                }

                D(bug("[AROS DRM] exec: XY_SRC_COPY_BLT src=(%d,%d) "
                    "dst=(%d,%d) %dx%d bpp=%u sp=%u dp=%u\n",
                    (int)sx, (int)sy, (int)dx, (int)dy,
                    (int)(dx1 - dx + 1), (int)(dy1 - dy + 1),
                    (unsigned int)bpp, (unsigned int)srcpitch,
                    (unsigned int)dstpitch));

                /* X2/Y2 are EXCLUSIVE per the PRM. */
                blt_src_copy(entry_map[(pos + (drm_batch_wide ? 8 : 7)) - start],
                    entry_map[(pos + 4) - start],
                    bpp, srcpitch, dstpitch,
                    sx, sy, dx, dy, dx1 - dx, dy1 - dy, srcbase, dstbase);
                if (dstpitch >= 4096 && (dx1 - dx + 1) >= 512)
                    probe_screen_row(dstbase, dstpitch, bpp,
                        dy1 - dy, dx1 - dx + 1);
                pos += drm_batch_wide ? 10 : 8;
                continue;
            }

            /* Unsupported 2D opcode */
            ret = -1;
            break;
        }

        /* Unknown command: cannot reliably walk the batch */
        ret = -1;
        break;
    }

    if (addr_map)
        FreeVec(addr_map);
    if (entry_map)
        FreeVec(entry_map);

    return ret;
}

/*
 * Panel/connector topology, set once at probe time by the HIDD. Used to filter
 * the mode list: an eDP fixed panel (laptop) only offers modes <= its native
 * resolution (Linux offers just the panel's fixed mode), while a DP/HDMI monitor
 * (desktop) gets the full list. This keeps the driver universal: the mode list
 * adapts to whatever panel/monitor is attached.
 */
static BOOL drm_is_edp = FALSE;
static ULONG drm_panel_width = 0;
static ULONG drm_panel_height = 0;

void arosdrm_set_panel_native(BOOL is_edp, ULONG width, ULONG height)
{
    drm_is_edp = is_edp;
    drm_panel_width = width;
    drm_panel_height = height;
    D(bug("[AROS DRM] panel native: is_edp=%d %ux%u\n", (int)is_edp,
        (unsigned int)width, (unsigned int)height));
}

/*
 * Monitor/panel native mode read from EDID by the HIDD. When set, it is offered
 * as the preferred mode (first entry) of the connector, ahead of the static DMT
 * fallback list. The DTD is fully populated, so it can be selected directly.
 */
static BOOL drm_edid_mode_valid = FALSE;
static struct drm_mode_modeinfo drm_edid_mode;

/* Full list of detailed modes read from the monitor EDID (preferred first).
 * When present these replace the static DMT fallback list entirely, so we only
 * offer modes the sink actually advertises (avoids "no signal" on modes it
 * rejects, e.g. with wrong sync polarity). */
static struct drm_mode_modeinfo drm_edid_modes[NUM_MODES];
static int drm_edid_mode_count = 0;

void arosdrm_set_edid_modes(const struct drm_mode_modeinfo *modes, int count)
{
    if (!modes || count < 1)
        return;
    if (count > NUM_MODES)
        count = NUM_MODES;
    CopyMem((APTR)modes, drm_edid_modes, count * sizeof(drm_edid_modes[0]));
    drm_edid_mode_count = count;
    drm_edid_mode = modes[0];
    drm_edid_mode_valid = TRUE;
    D(bug("[AROS DRM] EDID modes: %d seeded (first %ux%u)\n", count,
          modes[0].hdisplay, modes[0].vdisplay));
}

void arosdrm_set_edid_mode(const struct drm_mode_modeinfo *mode)
{
    if (mode && mode->hdisplay && mode->vdisplay)
    {
        drm_edid_mode = *mode;
        drm_edid_mode_valid = TRUE;
        D(bug("[AROS DRM] EDID preferred mode: %ux%u@%u clk=%u\n",
              mode->hdisplay, mode->vdisplay, mode->vrefresh, mode->clock));
    }
}

/* EDID-less external output: prefer the static mode matching the BIOS
 * transcoder timing so the compositor picks a mode the sink already showed. */
static BOOL drm_prefer_valid = FALSE;
static ULONG drm_prefer_w, drm_prefer_h;

void arosdrm_set_preferred_mode(ULONG width, ULONG height)
{
    if (width >= 8 && height >= 8)
    {
        drm_prefer_w = width;
        drm_prefer_h = height;
        drm_prefer_valid = TRUE;
        bug("[AROS DRM] preferred (BIOS) mode override %lux%lu\n",
            width, height);
    }
}

/* Query the preferred mode (EDID first, else the BIOS override). Used by the
 * HIDD's NominalDimensions so graphics.library's BestModeIDA picks it. */
BOOL arosdrm_get_preferred_mode(ULONG *width, ULONG *height)
{
    if (drm_edid_mode_count > 0)
    {
        if (width)  *width  = drm_edid_modes[0].hdisplay;
        if (height) *height = drm_edid_modes[0].vdisplay;
        return TRUE;
    }
    if (drm_edid_mode_valid)
    {
        if (width)  *width  = drm_edid_mode.hdisplay;
        if (height) *height = drm_edid_mode.vdisplay;
        return TRUE;
    }
    if (drm_prefer_valid)
    {
        if (width)  *width  = drm_prefer_w;
        if (height) *height = drm_prefer_h;
        return TRUE;
    }
    return FALSE;
}

int drmOpen(const char *name, const char *busid)
{
    D(bug("[AROS DRM] drmOpen(%s)\n", name));
    return 0;
}

int drmClose(int fd)
{
    return 0;
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    int ret = -1;

    /* DRM ioctl request numbers are 32-bit; tolerate callers that pass them
     * sign-extended through an int. */
    request &= 0xffffffffUL;

    D(bug("[AROS DRM] drmIoctl: request=0x%lx\n", request));

    switch (request)
    {
    /* GEM buffer management */
    case DRM_IOCTL_I915_GEM_CREATE:
    {
        struct drm_i915_gem_create *create = arg;
        create->handle = alloc_bo(create->size);
        ret = create->handle ? 0 : -1;
        break;
    }

    case DRM_IOCTL_GEM_CLOSE:
    {
        struct drm_gem_close *close = arg;
        free_bo(close->handle);
        ret = 0;
        break;
    }

    case DRM_IOCTL_GEM_FLINK:
    {
        /* FIXME: implement proper flink */
        struct drm_gem_flink *flink = arg;
        flink->name = flink->handle;
        ret = 0;
        break;
    }

    case DRM_IOCTL_GEM_OPEN:
    {
        /* Single-process flink namespace: the name *is* the handle.  Take a
         * real reference so iris can import a HIDD BO without the HIDD close
         * freeing the backing store under it. */
        struct drm_gem_open *open = arg;
        gem_bo_entry *entry;

        gem_lock_get();
        entry = find_bo(open->name);
        if (entry)
        {
            entry->refcount++;
            open->handle = open->name;
            open->size = entry->size;
            ret = 0;
        }
        else
        {
            open->handle = 0;
            open->size = 0;
            ret = -1;
        }
        gem_lock_put();
        break;
    }

    case DRM_IOCTL_I915_GEM_MMAP:
    {
        struct drm_i915_gem_mmap *mmap_arg = arg;
        gem_bo_entry *entry = find_bo(mmap_arg->handle);
        if (entry)
        {
            if (!entry->data)
                ret = -1;
            else
            {
                /* Kernel uAPI: the kernel writes the mapped user address into
                 * addr_ptr (an output field). The AROS GEM backing is a plain
                 * CPU pointer, so hand it back directly (Mesa iris reads
                 * mmap_arg.addr_ptr after the ioctl). */
                mmap_arg->addr_ptr = (uint64_t)(unsigned long)entry->data;
                ret = 0;
            }
        }
        break;
    }

    case DRM_IOCTL_I915_GEM_USERPTR:
        /* Not supported: iris uses GEM_CREATE, not userptr. */
        ret = -1;
        break;

    case DRM_IOCTL_I915_GEM_PWRITE:
    {
        struct drm_i915_gem_pwrite *pwrite = arg;
        gem_bo_entry *entry = find_bo(pwrite->handle);
        if (!entry && gem_was_freed(pwrite->handle))
            bug("[AROS DRM] *** PWRITE to FREED handle=%u (UAF)\n", pwrite->handle);
        if (entry && pwrite->data_ptr)
        {
            ULONG copy_size = pwrite->size;
            if (pwrite->offset > entry->size)
                copy_size = 0;
            else if (copy_size > entry->size - pwrite->offset)
                copy_size = entry->size - pwrite->offset;
            if (copy_size)
            {
                CopyMem((APTR)(unsigned long)pwrite->data_ptr,
                        (APTR)((IPTR)entry->data + pwrite->offset),
                        copy_size);
                arosdrm_gem_check_all("PWRITE");
            }
            ret = 0;
        }
        break;
    }

    case DRM_IOCTL_I915_GEM_PREAD:
    {
        struct drm_i915_gem_pread *pread = arg;
        gem_bo_entry *entry = find_bo(pread->handle);
        if (!entry && gem_was_freed(pread->handle))
            bug("[AROS DRM] *** PREAD from FREED handle=%u (UAF)\n", pread->handle);
        if (entry && pread->data_ptr)
        {
            ULONG copy_size = pread->size;
            if (pread->offset > entry->size)
                copy_size = 0;
            else if (copy_size > entry->size - pread->offset)
                copy_size = entry->size - pread->offset;
            if (copy_size)
            {
                CopyMem((APTR)((IPTR)entry->data + pread->offset),
                        (APTR)(unsigned long)pread->data_ptr,
                        copy_size);
                arosdrm_gem_check_all("PREAD");
            }
            ret = 0;
        }
        break;
    }

    case DRM_IOCTL_I915_GEM_SET_DOMAIN:
        ret = 0;
        break;

    case DRM_IOCTL_I915_GEM_SW_FINISH:
    {
        struct drm_i915_gem_sw_finish *fin = arg;
        gem_bo_entry *entry = fin ? find_bo(fin->handle) : NULL;
        if (entry)
        {
            gem_bo_flush(entry);
            __asm__ __volatile__("mfence" ::: "memory");
        }
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_BUSY:
    {
        struct drm_i915_gem_busy *busy = arg;
        busy->busy = 0; /* Always not busy in this simple implementation */
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_WAIT:
        ret = 0; /* Always ready */
        break;

    case DRM_IOCTL_I915_GEM_MMAP_GTT:
    {
        struct drm_i915_gem_mmap_gtt *mmap_gtt = arg;
        gem_bo_entry *entry = find_bo(mmap_gtt->handle);
        if (entry)
        {
            /* Return the offset = address for GTT mapping.
               The caller will use this to access the buffer. */
            mmap_gtt->offset = (uint64_t)(unsigned long)entry->data;
            ret = 0;
        }
        break;
    }

    case DRM_IOCTL_I915_GEM_SET_TILING:
    {
        struct drm_i915_gem_set_tiling *set = arg;
        set->tiling_mode = set->tiling_mode; /* Accept any tiling */
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_GET_TILING:
    {
        struct drm_i915_gem_get_tiling *get = arg;
        get->tiling_mode = I915_TILING_NONE;
        get->swizzle_mode = 0;
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_CONTEXT_CREATE:
    {
        struct drm_i915_gem_context_create *ctx = arg;
        ctx->ctx_id = g_next_ctx_id++;
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_CONTEXT_DESTROY:
    {
        struct drm_i915_gem_context_destroy *d = arg;

        if (d && ctx_destroy_fn)
            ctx_destroy_fn(ctx_destroy_ctx, (int)d->ctx_id);
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_EXECBUFFER2:
    {
        struct drm_i915_gem_execbuffer2 *execbuf = arg;
        struct drm_i915_gem_exec_object2 *objects;

        if (!execbuf || !execbuf->buffers_ptr || execbuf->buffer_count < 1)
        {
            ret = -1;
            break;
        }

        objects = (struct drm_i915_gem_exec_object2 *)(unsigned long)execbuf->buffers_ptr;

        /* Serialise the whole PPGTT-map + execute path between contexts. */
        arosd_exec_lock();

        D(bug("[AROS DRM] EXECBUFFER2: count=%u start=%u len=%u flags=0x%llx\n",
            execbuf->buffer_count, execbuf->batch_start_offset,
            execbuf->batch_len, (unsigned long long)execbuf->flags));

        /*
         * Try real hardware submission first: hand the batch BO (objects[0])
         * to the HIDD's GPU ring. On any failure, fall through to the software
         * BLT interpreter (self-protecting, same as before).
         */
#ifndef I915_EXEC_RING_MASK
#define I915_EXEC_RING_MASK (7 << 0)
#endif
        if (gpu_submit_fn && execbuf->batch_start_offset == 0)
        {
            int hw_ctx_id = (int)execbuf->rsvd1;
            gem_bo_entry *b = find_bo(objects[0].handle);
            if (b && b->data)
            {
                int is_blt = ((execbuf->flags & I915_EXEC_RING_MASK) ==
                              I915_EXEC_BLT);
                /* Map every exec object's GPU VA (iris softpin offset) to its
                 * physical backing so the context PPGTT resolves them, and
                 * write every object's CPU-cached contents back to memory so
                 * the GPU does not read stale state/vertex data. */
                if (ppgtt_map_fn)
                {
                    unsigned i;
                    for (i = 0; i < execbuf->buffer_count; i++)
                    {
                        gem_bo_entry *e = find_bo(objects[i].handle);
                        if (e && e->data)
                        {
                            /* Mesa iris keeps its BOs CPU-mapped and writes them
                             * directly, so every exec object still has to be
                             * written back before the GPU reads it. */
                            ppgtt_map_fn(ppgtt_map_ctx, hw_ctx_id,
                                objects[i].offset,
                                (unsigned long long)(IPTR)e->data, e->size);
                            gem_bo_flush(e);
                        }
                    }
                    __asm__ __volatile__("sfence" ::: "memory");
                    __asm__ __volatile__("mfence" ::: "memory");
                }
                D(bug("[AROS DRM] EXECBUFFER2: count=%u len=%u flags=0x%llx "
                    "batch h=%u off=0x%llx\n",
                    execbuf->buffer_count, execbuf->batch_len,
                    (unsigned long long)execbuf->flags, objects[0].handle,
                    (unsigned long long)objects[0].offset));
                if (gpu_submit_fn(gpu_submit_ctx, hw_ctx_id, is_blt,
                                  b->offset64, b->data, execbuf->batch_len) == 0)
                {
                    ret = 0;
                    arosd_exec_unlock();
                    break;
                }
                D(bug("[AROS DRM] GPU submit failed, using software BLT\n"));
            }
        }

        if (exec_batch(objects, execbuf->buffer_count,
                       execbuf->batch_start_offset, execbuf->batch_len) == 0)
            ret = 0;
        else
        {
            /* FIXME: proper errno */
            bug("[AROS DRM] EXECBUFFER2: batch execution failed\n");
            ret = -1;
        }
        arosd_exec_unlock();
        break;
    }

    case DRM_IOCTL_I915_GETPARAM:
    {
        struct drm_i915_getparam *gp = arg;
        int v = 0;

        if (!gp || !gp->value)
        {
            ret = -1;
            break;
        }

        switch (gp->param)
        {
        case I915_PARAM_CHIPSET_ID:
            v = g_pci_device_id ? g_pci_device_id : 0x1912; /* SKL GT2 */
            break;
        case I915_PARAM_REVISION:
            v = 0;
            break;
        case I915_PARAM_HAS_BLT:
        case I915_PARAM_HAS_EXECBUF2:
        case I915_PARAM_HAS_RELAXED_FENCING:
        case I915_PARAM_HAS_LLC:
        case I915_PARAM_HAS_ALIASING_PPGTT:
        case I915_PARAM_HAS_EXEC_NO_RELOC:
        case I915_PARAM_HAS_EXEC_HANDLE_LUT:
        case I915_PARAM_HAS_EXEC_BATCH_FIRST:
        case I915_PARAM_HAS_EXEC_FENCE_ARRAY:
        case I915_PARAM_HAS_CONTEXT_ISOLATION:
            v = 1;
            break;
        /* Gen9 GT2 topology (see i915_capabilities): 1 slice, 3 subslices,
         * 8 EUs/subslice = 24. The timestamp counter runs at 12 MHz. */
        case I915_PARAM_SUBSLICE_TOTAL:
            v = 3;
            break;
        case I915_PARAM_EU_TOTAL:
            v = 24;
            break;
        case I915_PARAM_SLICE_MASK:
            v = 0x1;
            break;
        case I915_PARAM_SUBSLICE_MASK:
            v = 0x7;
            break;
        case I915_PARAM_CS_TIMESTAMP_FREQUENCY:
            v = 12000000;
            break;
        default:
            v = 0;
            break;
        }
        *(int *)(unsigned long)gp->value = v;
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_GET_APERTURE:
    {
        struct drm_i915_gem_get_aperture *ap = arg;
        ap->aper_size = (uint64_t)gtt_aperture_size;
        ap->aper_available_size = (uint64_t)gtt_aperture_size / 2;
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_MADVISE:
    {
        struct drm_i915_gem_madvise *madv = arg;
        madv->retained = 1;   /* backing store is always retained */
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_SET_CACHING:
        ret = 0;
        break;

    case DRM_IOCTL_I915_GEM_CONTEXT_GETPARAM:
    {
        struct drm_i915_gem_context_param *p = arg;
        switch (p->param)
        {
        case I915_CONTEXT_PARAM_GTT_SIZE:
            /* Mesa iris needs the *context virtual address space* size here
             * (it requires gtt_size > IRIS_MEMZONE_OTHER_START = 12 GB), not
             * the 256 MB GGTT aperture.
             *
             * Note: iris's util_vma_heap_alloc allocates from the TOP of a hole,
             * so the OTHER zone (= [12G, gtt_size-4G)) hands out its BOs
             * (depth/aux-map/...) starting just below gtt_size. With the 48-bit
             * space those VAs are huge (depth gtt=0xfffffffeffefe000), but the
             * AROS 4-level PPGTT walk ignores bits[63:48] so they map fine and
             * are NOT the hang cause (capping to 32 GB only moved the VA to
             * 0x6ffefe000 and slightly hurt throughput). Keep the full 48-bit
             * space, matching what a real i915 context reports. */
            p->value = (uint64_t)(1ULL << 48);
            break;
        default:
            p->value = 0;
            break;
        }
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GEM_CONTEXT_SETPARAM:
        ret = 0;
        break;

    case DRM_IOCTL_I915_QUERY:
    {
        /* No topology/engine query support: report a negative length so Mesa
         * falls back to the per-parameter (SLICE_MASK/EU_TOTAL/...) path or
         * the static gen9 table. */
        struct drm_i915_query *q = arg;
        if (q && q->num_items)
        {
            struct drm_i915_query_item *it =
                (struct drm_i915_query_item *)(unsigned long)q->items_ptr;
            if (it)
                it[0].length = -1;
        }
        ret = -1;
        break;
    }

    case DRM_IOCTL_I915_REG_READ:
    {
        struct drm_i915_reg_read *rr = arg;
        rr->val = 0;
        ret = 0;
        break;
    }

    case DRM_IOCTL_I915_GET_RESET_STATS:
    {
        struct drm_i915_reset_stats *rs = arg;
        rs->reset_count = 0;
        rs->batch_active = 0;
        rs->batch_pending = 0;
        ret = 0;
        break;
    }

    /* PRIME / syncobj: minimal single-process emulation. Syncobjs are just
     * handle counters and are always signalled. */
    case DRM_IOCTL_SYNCOBJ_CREATE:
    {
        struct drm_syncobj_create *sc = arg;
        sc->handle = g_next_ctx_id++;
        ret = 0;
        break;
    }

    case DRM_IOCTL_SYNCOBJ_DESTROY:
    case DRM_IOCTL_SYNCOBJ_WAIT:
        ret = 0;
        break;

    case DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD:
    case DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE:
    {
        struct drm_syncobj_handle *sh = arg;
        /* Keep the handle value; expose it as a fake fd (same number) so
         * handle<->fd round-trips inside one process. */
        if (request == DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE)
            sh->handle = (uint32_t)sh->fd;
        else
            sh->fd = (int32_t)sh->handle;
        ret = 0;
        break;
    }

    /* Modesetting ioctls */
    case DRM_IOCTL_MODE_GETRESOURCES:
    {
        struct drm_mode_card_res *res = arg;
        /* Always return counts first.
           The caller does 2 calls: 1st with NULL pointers to get counts,
           2nd with allocated buffers pointed by the pointers. */
        static uint32_t crtc_ids[] = { 1 };
        static uint32_t conn_ids[] = { 1 };
        static uint32_t enc_ids[] = { 1 };

        res->min_width = 640;
        res->max_width = 4096;
        res->min_height = 480;
        res->max_height = 4096;

        res->count_fbs = 0;
        res->count_crtcs = 1;
        res->count_connectors = 1;
        res->count_encoders = 1;

        if (res->crtc_id_ptr)
            CopyMem(crtc_ids, (APTR)(unsigned long)res->crtc_id_ptr, sizeof(crtc_ids));

        if (res->connector_id_ptr)
            CopyMem(conn_ids, (APTR)(unsigned long)res->connector_id_ptr, sizeof(conn_ids));

        if (res->encoder_id_ptr)
            CopyMem(enc_ids, (APTR)(unsigned long)res->encoder_id_ptr, sizeof(enc_ids));

        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_GETCONNECTOR:
    {
        struct drm_mode_get_connector *conn = arg;
        static struct drm_mode_modeinfo modes[] =
        {
            /* Standard VESA DMT / CEA modes (external monitor).
             * .flags carries the sync polarity (DRM_MODE_FLAG_*): positive
             * (PHSYNC|PVSYNC) or negative (NHSYNC|NVSYNC) - without it the mode
             * is programmed with the wrong polarity and the sink won't lock. */
            { .clock = 65000,
              .hdisplay = 1024, .hsync_start = 1048, .hsync_end = 1184, .htotal = 1344,
              .vdisplay = 768, .vsync_start = 771, .vsync_end = 777, .vtotal = 806,
              .vrefresh = 60, .name = "1024x768", .type = DRM_MODE_TYPE_PREFERRED,
              .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
            { .clock = 148500,
              .hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
              .vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
              .vrefresh = 60, .name = "1920x1080", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 146250,
              .hdisplay = 1680, .hsync_start = 1784, .hsync_end = 1960, .htotal = 2240,
              .vdisplay = 1050, .vsync_start = 1053, .vsync_end = 1059, .vtotal = 1089,
              .vrefresh = 60, .name = "1680x1050", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
            { .clock = 162000,
              .hdisplay = 1600, .hsync_start = 1664, .hsync_end = 1856, .htotal = 2160,
              .vdisplay = 1200, .vsync_start = 1201, .vsync_end = 1204, .vtotal = 1250,
              .vrefresh = 60, .name = "1600x1200", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 108000,
              .hdisplay = 1600, .hsync_start = 1624, .hsync_end = 1704, .htotal = 1800,
              .vdisplay = 900, .vsync_start = 901, .vsync_end = 904, .vtotal = 1000,
              .vrefresh = 60, .name = "1600x900", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
            { .clock = 106500,
              .hdisplay = 1440, .hsync_start = 1520, .hsync_end = 1672, .htotal = 1904,
              .vdisplay = 900, .vsync_start = 903, .vsync_end = 909, .vtotal = 934,
              .vrefresh = 60, .name = "1440x900", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
            { .clock = 121750,
              .hdisplay = 1400, .hsync_start = 1488, .hsync_end = 1632, .htotal = 1864,
              .vdisplay = 1050, .vsync_start = 1053, .vsync_end = 1057, .vtotal = 1089,
              .vrefresh = 60, .name = "1400x1050", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 85500,
              .hdisplay = 1366, .hsync_start = 1436, .hsync_end = 1579, .htotal = 1792,
              .vdisplay = 768, .vsync_start = 771, .vsync_end = 774, .vtotal = 798,
              .vrefresh = 60, .name = "1366x768", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 108000,
              .hdisplay = 1280, .hsync_start = 1328, .hsync_end = 1440, .htotal = 1688,
              .vdisplay = 1024, .vsync_start = 1025, .vsync_end = 1028, .vtotal = 1066,
              .vrefresh = 60, .name = "1280x1024", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 108000,
              .hdisplay = 1280, .hsync_start = 1376, .hsync_end = 1488, .htotal = 1800,
              .vdisplay = 960, .vsync_start = 961, .vsync_end = 964, .vtotal = 1000,
              .vrefresh = 60, .name = "1280x960", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 83500,
              .hdisplay = 1280, .hsync_start = 1352, .hsync_end = 1480, .htotal = 1680,
              .vdisplay = 800, .vsync_start = 803, .vsync_end = 809, .vtotal = 831,
              .vrefresh = 60, .name = "1280x800", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
            { .clock = 74250,
              .hdisplay = 1280, .hsync_start = 1390, .hsync_end = 1430, .htotal = 1650,
              .vdisplay = 720, .vsync_start = 725, .vsync_end = 730, .vtotal = 750,
              .vrefresh = 60, .name = "1280x720", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 108000,
              .hdisplay = 1152, .hsync_start = 1216, .hsync_end = 1344, .htotal = 1600,
              .vdisplay = 864, .vsync_start = 865, .vsync_end = 868, .vtotal = 900,
              .vrefresh = 75, .name = "1152x864", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 40000,
              .hdisplay = 800, .hsync_start = 840, .hsync_end = 968, .htotal = 1056,
              .vdisplay = 600, .vsync_start = 601, .vsync_end = 605, .vtotal = 628,
              .vrefresh = 60, .name = "800x600", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
            { .clock = 25175,
              .hdisplay = 640, .hsync_start = 656, .hsync_end = 752, .htotal = 800,
              .vdisplay = 480, .vsync_start = 490, .vsync_end = 492, .vtotal = 525,
              .vrefresh = 60, .name = "640x480", .type = DRM_MODE_TYPE_DRIVER,
              .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
        };
        int num_modes = sizeof(modes) / sizeof(modes[0]);
        int vis, out = 0;
        static struct drm_mode_modeinfo filtered[NUM_MODES];

        /*
         * Seed with the EDID modes first (preferred first), then append the
         * static DMT fallback list, dropping duplicates. Offering the full
         * static list keeps every resolution available even when the monitor's
         * EDID advertises only one detailed timing (e.g. 1920x1080). The EDID
         * entries win (they carry the monitor's true timings/polarity).
         */
        if (drm_edid_mode_count > 0)
        {
            int i;
            for (i = 0; i < drm_edid_mode_count && out < NUM_MODES; i++)
                filtered[out++] = drm_edid_modes[i];
        }
        else if (drm_edid_mode_valid)
            filtered[out++] = drm_edid_mode;

        /* Static DMT list (skip duplicates of an EDID mode) */
        for (vis = 0; vis < num_modes && out < NUM_MODES; vis++)
        {
            int dup = 0, i;
            for (i = 0; i < out; i++)
            {
                if (filtered[i].hdisplay == modes[vis].hdisplay &&
                    filtered[i].vdisplay == modes[vis].vdisplay &&
                    filtered[i].clock == modes[vis].clock)
                {
                    dup = 1;
                    break;
                }
            }
            if (dup)
                continue;
            if (drm_is_edp && drm_panel_width >= 8 && drm_panel_height >= 8 &&
                (modes[vis].hdisplay > drm_panel_width ||
                 modes[vis].vdisplay > drm_panel_height))
                continue;
            filtered[out++] = modes[vis];
        }

        /*
         * EDID-less external output (e.g. passive DP->HDMI adapter): the sink
         * only really supports a subset of modes, and the SKL pipe scaler used
         * to fit the others has proven unreliable for some ratios. Drop the
         * known-bad ones so everything still offered actually displays:
         *   640x480, 1600x900  - not sink-supported / never display.
         *   1280x960, 800x600  - scaler latch failure (garbled / not centred).
         * (Matches Linux, which only offers the sink-supported set.)
         */
#ifndef INTEL_EDIDLESS_MODE_BLOCKLIST
#define INTEL_EDIDLESS_MODE_BLOCKLIST 1
#endif
        if (INTEL_EDIDLESS_MODE_BLOCKLIST &&
            drm_prefer_valid && drm_edid_mode_count == 0 && !drm_edid_mode_valid)
        {
            int i, w = 0;
            for (i = 0; i < out; i++)
            {
                ULONG w_ = filtered[i].hdisplay, h_ = filtered[i].vdisplay;

                /*
                 * The block only applies to modes that would have to be SCALED
                 * to the sink (the flaky SKL pipe-scaler path). A mode that IS
                 * the sink's native timing runs 1:1 (no scaler) and is always
                 * fine - so never block it, even if it is in the bad set. This
                 * is what lets a monitor whose native is one of these small
                 * resolutions use it. (No EDID here, so the BIOS timing is the
                 * only "native" we know.)
                 */
                if (w_ == drm_prefer_w && h_ == drm_prefer_h)
                {
                    filtered[w++] = filtered[i];
                    continue;
                }

                /*
                 * Only 640x480 is a hard drop: this HDMI sink does not accept
                 * it (confirmed by the Linux mode list). The other historical
                 * drops (800x600/1280x960/1600x900/1366x768) are re-enabled:
                 * with the boot-1024 + early-PIPESRC + DPLL-after-scaler
                 * improvements they are worth offering/testing again.
                 */
                if (w_ == 640 && h_ == 480)
                    continue;
                filtered[w++] = filtered[i];
            }
            out = w;
        }

        /*
         * EDID-less external output: move the static mode matching the BIOS
         * timing to the front so it becomes the preferred/default mode.
         */
        if (drm_prefer_valid && drm_edid_mode_count == 0 && !drm_edid_mode_valid)
        {
            int i;
            for (i = 1; i < out; i++)
            {
                if (filtered[i].hdisplay == drm_prefer_w &&
                    filtered[i].vdisplay == drm_prefer_h)
                {
                    struct drm_mode_modeinfo tmp = filtered[0];
                    filtered[0] = filtered[i];
                    filtered[i] = tmp;
                    break;
                }
            }
        }

        /* Keep the first surviving mode marked PREFERRED */
        {
            int i;
            for (i = 0; i < out; i++)
                filtered[i].type = (i == 0) ? (DRM_MODE_TYPE_PREFERRED | DRM_MODE_TYPE_DRIVER)
                                            : DRM_MODE_TYPE_DRIVER;
        }

        conn->connector_id = 1;
        conn->encoder_id = 0;
        conn->connection = DRM_MODE_CONNECTED;
        conn->mm_width = 300;
        conn->mm_height = 200;
        conn->subpixel = 0;
        conn->connector_type = DRM_MODE_CONNECTOR_VGA;
        conn->connector_type_id = 1;

        conn->count_modes = out;
        conn->count_props = 0;
        conn->count_encoders = 0;

        if (conn->modes_ptr)
            CopyMem(filtered, (APTR)(unsigned long)conn->modes_ptr, out * sizeof(filtered[0]));

        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_GETENCODER:
    {
        struct drm_mode_get_encoder *enc = arg;
        enc->encoder_id = 1;
        enc->encoder_type = DRM_MODE_ENCODER_DAC;
        enc->possible_crtcs = 1;
        enc->possible_clones = 0;
        enc->crtc_id = 1;
        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_GETCRTC:
    {
        struct drm_mode_crtc *crtc = arg;
        crtc->crtc_id = 1;
        crtc->x = 0;
        crtc->y = 0;
        crtc->fb_id = 0;
        crtc->mode_valid = 0;
        crtc->gamma_size = 0;
        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_ADDFB:
    {
        struct drm_mode_fb_cmd *fb = arg;
        static uint32_t next_fb_id = 1;
        fb->fb_id = next_fb_id++;
        D(bug("[AROS DRM] AddFB: id=%u, %ux%u, pitch=%u\n",
            fb->fb_id, fb->width, fb->height, fb->pitch));
        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_ADDFB2:
    {
        struct drm_mode_fb_cmd2 *fb2 = arg;
        static uint32_t next_fb_id2 = 100;
        fb2->fb_id = next_fb_id2++;
        D(bug("[AROS DRM] AddFB2: id=%u, %ux%u\n",
            fb2->fb_id, fb2->width, fb2->height));
        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_RMFB:
        ret = 0;
        break;

    case DRM_IOCTL_MODE_SETCRTC:
    {
        struct drm_mode_crtc *crtc = arg;
        D(bug("[AROS DRM] SetCrtc: crtc=%u, fb=%u, %ux%u\n",
            crtc->crtc_id, crtc->fb_id, crtc->mode.hdisplay, crtc->mode.vdisplay));
        ret = 0;
        break;
    }

    case DRM_IOCTL_MODE_CURSOR:
        ret = 0;
        break;

    case DRM_IOCTL_MODE_DIRTYFB:
        ret = 0;
        break;

    case DRM_IOCTL_MODE_PAGE_FLIP:
        ret = 0;
        break;

    default:
        bug("[AROS DRM] Unsupported ioctl 0x%lx\n", request);
        ret = -1;
        break;
    }

    return ret;
}

void *drmMMap(int fd, uint32_t handle, VOID (*unmapped)(APTR), APTR data)
{
    gem_bo_entry *entry = find_bo(handle);
    if (entry)
        return entry->data;
    return NULL;
}

void drmMUnmap(int fd, uint32_t handle)
{
}

drmVersionPtr drmGetVersion(int fd)
{
    return NULL;
}

void drmFreeVersion(drmVersionPtr ptr) {}

int drmCreateContext(int fd, drm_context_t *handle) { return 0; }
int drmDestroyContext(int fd, drm_context_t handle) { return 0; }
void *drmMalloc(int size) { return AllocVec(size, MEMF_CLEAR); }
void drmFree(void *pt) { if (pt) FreeVec(pt); }
int drmCommandNone(int fd, unsigned long cmd) { return 0; }
int drmCommandRead(int fd, unsigned long cmd, void *data, unsigned long size) { return 0; }
int drmCommandWrite(int fd, unsigned long cmd, void *data, unsigned long size) { return 0; }
int drmCommandWriteRead(int fd, unsigned long cmd, void *data, unsigned long size) { return 0; }
