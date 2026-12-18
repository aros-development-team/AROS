/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Native AROS IntelHD GPU command rings (Gen8/9, legacy ring mode).

    Point 4 / Option A2. Hand-ported from Linux 5.4 i915 register programming
    (no Linux-kernel code reused). One ring per engine:

        intelhd_ring_init(carddata, engine)               - bring an engine up
        intelhd_ring_submit(carddata, engine, batch, len) - submit a GEM batch BO
        intelhd_ring_submit_buf(carddata, engine, virt, len) - submit raw dwords
        intelhd_ring_wait(carddata, engine, timeout)
        intelhd_ring_fini(carddata, engine)

    Engines: INTEL_RING_RCS (render, mmio base 0x2000) and INTEL_RING_BCS
    (blitter, mmio base 0x22000). The 2D BLT batches go to BCS; future 3D
    (Mesa iris) render batches go to RCS.

    Design (proven by the selftest on both SKL and KBL):
      - The engine runs the ring in LEGACY mode (GFX_RUN_LIST_ENABLE clear,
        RING_START/CTL/HEAD/TAIL). Execlists is not used (simpler, proven).
      - A submit copies the batch (minus its trailing MI_BATCH_BUFFER_END) into
        the ring, appends a breadcrumb (MI_STORE_DWORD_IMM of an incrementing
        seqno to a GEM BO), advances RING_TAIL, and polls the breadcrumb. The
        engine only executes up to RING_TAIL, so it idles after the breadcrumb.
      - GEM buffers are GPU-visible via Point 3's GTT PTEs (page-aligned).
      - Completion reads MUST be volatile (the GPU updates the memory async).
*/

#include "intelhd_intern.h"

#include <aros/debug.h>
#include <proto/exec.h>
#include <exec/types.h>
#include <string.h>
#include <stdio.h>

#include <libdrm/arosdrm.h>
#include <intel_bufmgr.h>

#define DEBUG 0
#include <aros/debug.h>

/*
 * The isolated GPU 2D BLT self-tests (XY_COLOR_BLT / XY_SRC_COPY_BLT) are kept
 * for reference but off by default: the BCS legacy-ring BLT path was found
 * unusable on Gen9 (see handoff3d.md sec 53). Enable to re-run them.
 */
#ifndef INTEL_RING_2D_TESTS
#define INTEL_RING_2D_TESTS 0
#endif

/*
 * Execlist submission config (validated on KBL, outlap3d_46):
 *   - the ELSP must be written for BOTH ports (empty port 1, then ours), or
 *     the hardware does not latch the execlist (test #33/#34 A/B);
 *   - CTX_DESC_FORCE_RESTORE is NOT needed on the first submission (the
 *     two-port, no-FORCE_RESTORE config executed).
 */
#ifndef INTEL_ELSP_SINGLE_PORT
#define INTEL_ELSP_SINGLE_PORT 0   /* 0 = write both ports like Linux */
#endif
/* TEST: do not wait for the breadcrumb on every submit; only synchronise when
 * the circular ring is about to be overwritten.  This batches submissions and
 * removes the per-batch CPU<->GPU round trip.  Present correctness needs a
 * wait at frame end (not yet added) - visual tearing is expected here. */
#ifndef INTEL_ASYNC_TEST
#define INTEL_ASYNC_TEST 0
#endif
/* Diagnostic fallback: force the 12-dword TLB/state-cache PIPE_CONTROL on
 * every submit while more than one pipe screen is open.  Not needed with
 * per-context PPGTT (the normal path only invalidates on g_ppgtt_dirty). */
#ifndef INTEL_FORCE_MW_PC
#define INTEL_FORCE_MW_PC 0
#endif

#ifndef INTEL_CTX_FORCE_RESTORE
/*
 * Force a full logical-context reload (CTX_DESC_FORCE_RESTORE) on every ELSP
 * submission. The hang recovery soft-resets and rebuilds the context with the
 * same ctx_id; without a forced restore the GPU can keep using a stale cached
 * LRC, which shows up as the post-recovery FAULT=0xc1 cascade. (sec 96)
 */
#define INTEL_CTX_FORCE_RESTORE 0
#endif

/* ------------------------------------------------------------------------- */
/* Register / command constants (Linux i915_reg.h, intel_lrc.h, gpu_commands) */
/* ------------------------------------------------------------------------- */

/* Per-engine MMIO bases. */
#define RCS_MMIO_BASE        0x2000
#define BCS_MMIO_BASE        0x22000

#define RING_TAIL(base)              ((base) + 0x30)
#define RING_HEAD(base)              ((base) + 0x34)
/* RING_HEAD dword: [31:21] = wrap count, [20:2] = byte offset, [1:0] MBZ.
 * The wrap count is incremented by the hardware every time the ring wraps, so
 * a completion poll must mask it off (the old full-register compare made every
 * wrap look like a submit timeout). */
#define RING_HEAD_OFFSET_MASK        0x001fffff
#define RING_START(base)             ((base) + 0x38)
#define RING_CTL(base)               ((base) + 0x3c)
#define RING_CTL_SIZE(size)          ((size) - 4096)
#define RING_VALID                   (1 << 0)
#define RING_MI_MODE(base)           ((base) + 0x9c)
#define MODE_IDLE                    (1 << 9)
#define STOP_RING                    (1 << 8)
#define RING_MODE_GEN7(base)         ((base) + 0x29c)
#define GFX_RUN_LIST_ENABLE          (1 << 15)
#define RING_HWS_PGA(base)           ((base) + 0x80)
#define RING_HWSTAM(base)            ((base) + 0x98)
#define RING_ACTHD(base)             ((base) + 0x74)
#define RING_ACTHD_UDW(base)         ((base) + 0x5c)

/* Forcewake (Gen9 domains; registers are MASKED: high 16 = write mask). */
#define FORCEWAKE_RENDER_GEN9       0xa278
#define FORCEWAKE_ACK_RENDER_GEN9   0x0d84
#define FORCEWAKE_BLITTER_GEN9      0xa188
#define FORCEWAKE_ACK_BLITTER_GEN9  0x130044
#define FORCEWAKE_KERNEL            (1 << 0)
#define FORCEWAKE_KERNEL_FALLBACK   (1 << 15)
#define MASKED_BIT_ENABLE(x)        ((x) | ((x) << 16))
#define MASKED_BIT_DISABLE(x)       ((x) << 16)

/* MI command encoding (intel_gpu_commands.h). */
#define MI_INSTR(opcode, flags)     (((opcode) << 23) | (flags))
#define MI_NOOP                     MI_INSTR(0, 0)
#define MI_BATCH_BUFFER_END         MI_INSTR(0x0a, 0)
#define MI_STORE_DWORD_IMM_GEN4     MI_INSTR(0x20, 2)
#define MI_FLUSH_DW                 MI_INSTR(0x26, 1)   /* gen6+ */
#define MI_BATCH_BUFFER_START_GEN8  MI_INSTR(0x31, 1)
#define MI_USE_GGTT                 (1 << 22)

/* PIPE_CONTROL flags (intel_gpu_commands.h).  The 6-dword form is used for
 * the PPGTT TLB invalidation prepended to a batch after a remap. */
#define GFX_OP_PIPE_CONTROL(len) \
    ((0x3 << 29) | (0x3 << 27) | (0x2 << 24) | ((len) - 2))
#define PIPE_CONTROL_TLB_INVALIDATE            (1 << 18)
#define PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE (1 << 11)
#define PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE  (1 << 10)
#define PIPE_CONTROL_VF_CACHE_INVALIDATE       (1 << 4)
#define PIPE_CONTROL_CONST_CACHE_INVALIDATE    (1 << 3)
#define PIPE_CONTROL_STATE_CACHE_INVALIDATE    (1 << 2)
#define PIPE_CONTROL_QW_WRITE                  (1 << 14)
#define PIPE_CONTROL_GLOBAL_GTT_IVB            (1 << 24)
#define PIPE_CONTROL_CS_STALL                  (1 << 20)
#define PIPE_CONTROL_RENDER_TARGET_FLUSH       (1 << 12)

/* 2D BLT (xf86-video-intel i830_reg.h) - used by the copy/fill self-tests. */
#define XY_SRC_COPY_BLT_CMD_T       ((2 << 29) | (0x53 << 22))
#define XY_SRC_COPY_BLT_WA_T        (1 << 21)
#define XY_SRC_COPY_BLT_WR_T        (1 << 20)
#define XY_COLOR_BLT_CMD_T          ((2 << 29) | (0x50 << 22))
#define XY_COLOR_BLT_WA_T           (1 << 21)
#define XY_COLOR_BLT_WR_T           (1 << 20)

#define RING_SIZE                   (64 * 4096)   /* power of two */

/* ------------------------------------------------------------------------- */
/* Execlists / logical ring context constants (Gen8/9)                       */
/* ------------------------------------------------------------------------- */

/* Execlists registers (Linux gt/intel_lrc.h). */
#define RING_ELSP(base)              ((base) + 0x230)
#define RING_EXECLIST_STATUS_LO(base) ((base) + 0x234)
#define RING_CONTEXT_CONTROL(base)   ((base) + 0x244)
#define RING_CONTEXT_STATUS_PTR(base) ((base) + 0x3a0)

#define CTX_CTRL_INHIBIT_SYN_CTX_SWITCH     (1 << 3)
#define CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT (1 << 0)
#define CTX_CTRL_ENGINE_CTX_SAVE_INHIBIT    (1 << 2)
#define CTX_CTRL_RS_CTX_ENABLE              (1 << 1)

/*
 * Logical ring context register-state indices (Linux gt/intel_lrc_reg.h).
 * The register state is an array of (mmio_offset, value) dword pairs.
 */
#define CTX_LRI_HEADER_0        0x01
#define CTX_CONTEXT_CONTROL     0x02
#define CTX_RING_HEAD           0x04
#define CTX_RING_TAIL           0x06
#define CTX_RING_BUFFER_START   0x08
#define CTX_RING_BUFFER_CONTROL 0x0a
#define CTX_BB_HEAD_U           0x0c
#define CTX_BB_HEAD_L           0x0e
#define CTX_BB_STATE            0x10
#define CTX_SECOND_BB_HEAD_U    0x12
#define CTX_SECOND_BB_HEAD_L    0x14
#define CTX_SECOND_BB_STATE     0x16
#define CTX_BB_PER_CTX_PTR      0x18
#define CTX_RCS_INDIRECT_CTX    0x1a
#define CTX_RCS_INDIRECT_CTX_OFFSET 0x1c
#define CTX_LRI_HEADER_1        0x21
#define CTX_CTX_TIMESTAMP       0x22
#define CTX_PDP3_UDW            0x24
#define CTX_PDP3_LDW            0x26
#define CTX_PDP2_UDW            0x28
#define CTX_PDP2_LDW            0x2a
#define CTX_PDP1_UDW            0x2c
#define CTX_PDP1_LDW            0x2e
#define CTX_PDP0_UDW            0x30
#define CTX_PDP0_LDW            0x32
#define CTX_LRI_HEADER_2        0x41
#define CTX_R_PWR_CLK_STATE     0x42
#define CTX_END                 0x44

/* Context descriptor flags (Linux i915_reg.h lrc_descriptor). */
#define GEN8_CTX_VALID                  (1 << 0)
#define GEN8_CTX_L3LLC_COHERENT         (1 << 5)
#define GEN8_CTX_PRIVILEGE              (1 << 8)
#define CTX_DESC_FORCE_RESTORE          (1ULL << 2)   /* gt/intel_lrc.c */
#define GEN8_CTX_ADDRESSING_MODE_SHIFT  3
#define INTEL_LEGACY_32B_CONTEXT        1
#define INTEL_LEGACY_64B_CONTEXT        3

#define MI_LOAD_REGISTER_IMM(x)  MI_INSTR(0x22, 2 * (x) - 1)
#define MI_LRI_FORCE_POSTED      (1 << 12)

/* Per-engine error/status registers. */
#define RING_IPEIR(base)         ((base) + 0x64)
#define RING_IPEHR(base)         ((base) + 0x68)
#define RING_ACTHD(base)         ((base) + 0x74)
#define GEN8_RING_FAULT_REG      0x4094   /* bit 0 = VALID (0000.0000 = no fault) */

/* Per-engine soft reset (KBL Vol 2c RESET_CTL + GEN6 GDRST). */
#define RING_RESET_CTL(base)         ((base) + 0xd0)
#define RESET_CTL_REQUEST_RESET      (1 << 0)
#define RESET_CTL_READY_FOR_RESET    (1 << 1)
#define RESET_CTL_MASK               (1 << 16)   /* bits 31:16 write-enable */
#define GEN6_GDRST                   0x941c
/* Gen8+ GT interrupt registers.  We poll completions through the HWS/CSB and
 * never install a GT IRQ handler, so mask everything: an unhandled GPU fault
 * interrupt otherwise storms the CPU and hard-locks the machine before the
 * submit timeout can recover. */
#define GEN8_GT_IMR(which)           (0x44304 + 0x10 * (which))
#define GEN8_GT_IIR(which)           (0x44308 + 0x10 * (which))
#define GEN8_GT_IER(which)           (0x4430c + 0x10 * (which))

/* Set when a batch fails to complete: the GT is wedged and any further MMIO
 * access can stall the whole PCIe bus (hard-lock).  We stop touching the GT
 * and let the app continue with a frozen 3D image so the machine survives and
 * the batch that hung the engine can be logged. */
static volatile int g_rcs_hung;

#define HUNG_BATCH_DWORDS 16384
/* Valid Gen9 3DPRIMITIVE header: DWordLength=5, sub-opcode=0, 3D opcode=3,
 * subtype=3, type=3.  Avoids matching vertex/constant data that happens to
 * have 0x7b in the top byte. */
#define IS_3DPRIM(d) ((((d) & 0xffu) == 5u) && ((((d) >> 16) & 0xffu) == 0u) && \
                      ((((d) >> 24) & 0x7u) == 3u) && ((((d) >> 27) & 0x3u) == 3u) && \
                      ((((d) >> 29) & 0x7u) == 3u))
static ULONG g_hung_batch[HUNG_BATCH_DWORDS];
static ULONG g_hung_dw, g_hung_head, g_hung_seq;
#define GEN6_GRDOM_RENDER            (1 << 1)

/* Gen8 4-level PPGTT entry flags (Linux i915_gem_gtt.h). */
#define GEN8_PTE_PRESENT  0x1ULL
#define GEN8_PTE_RW       0x2ULL
#define GEN8_PDE_PS_2M    0x80ULL   /* 2 MiB page in the PD */
#define GEN8_PPGTT_PTE    0x0ULL    /* WB/LLC: GPU reads through LLC.  CPU-write
                                     * buffers are clflushed before submit, so this is
                                     * coherent and far faster than PWT|PCD (uncached) */
#define GEN8_PPGTT_TBL    0x3ULL    /* present|rw for a table pointer */

/* Register offsets used inside the context register state (Linux i915_reg.h). */
#define RING_BBADDR(base)            ((base) + 0x140)
#define RING_BBADDR_UDW(base)        ((base) + 0x168)
#define RING_BBSTATE(base)           ((base) + 0x110)
#define RING_BB_PPGTT                (1 << 5)
#define RING_SBBADDR(base)           ((base) + 0x114)
#define RING_SBBSTATE(base)          ((base) + 0x118)
#define RING_SBBADDR_UDW(base)       ((base) + 0x11c)
#define RING_BB_PER_CTX_PTR(base)    ((base) + 0x1c0)
#define RING_INDIRECT_CTX(base)      ((base) + 0x1c4)
#define RING_INDIRECT_CTX_OFFSET(base) ((base) + 0x1c8)
#define RING_CTX_TIMESTAMP(base)     ((base) + 0x3a8)
#define GEN8_RING_PDP_UDW(base, n)   ((base) + 0x270 + (n) * 8 + 4)
#define GEN8_RING_PDP_LDW(base, n)   ((base) + 0x270 + (n) * 8)
#define GEN8_R_PWR_CLK_STATE         0x20c8   /* absolute (RCS range) */

/*
 * Context image layout (BDW PRM Vol 6, "Logical Ring Context Format"): the
 * image starts with a 4K Per-Process HW Status Page, then the ring/engine
 * context. Linux prepends a GuC shared page (index 0); we keep the same layout
 * so the descriptor->register-state stride (0x1000) matches Linux exactly.
 */
#define LRC_HEADER_PAGES    1       /* pages before the PPHWSP (GuC shared) */
#define LRC_STATE_PN        2       /* register state is 2 pages into the BO */
#define LRC_RCS_STATE_SIZE  (22 * 4096)   /* Gen9 RCS; unused tail is fine */
#define CONTEXT_BO_SIZE     (LRC_STATE_PN * 4096 + LRC_RCS_STATE_SIZE)

/* Global Hardware Status Page: CSB lives here (Linux gt/intel_engine.h). */
#define I915_HWS_CSB_BUF0_INDEX 0x10
#define I915_HWS_CSB_WRITE_INDEX 0x1f
#define GEN8_CSB_ENTRIES        6
#define GEN8_CSB_PTR_MASK       0x7
#define GEN8_CSB_READ_PTR_SHIFT 8
#define GEN8_CSB_READ_PTR_MASK  (GEN8_CSB_PTR_MASK << GEN8_CSB_READ_PTR_SHIFT)

/* ------------------------------------------------------------------------- */
/* Ring state (one per engine)                                               */
/* ------------------------------------------------------------------------- */

static const struct
{
    const char *name;
    ULONG       mmio_base;
} ring_engines[INTEL_RING_COUNT] =
{
    { "rcs", RCS_MMIO_BASE },
    { "bcs", BCS_MMIO_BASE },
};

typedef struct
{
    struct IntelHDCardData *cd;
    ULONG            mmio_base;
    const char      *name;
    drm_intel_bo    *ring_bo;
    drm_intel_bo    *hws_bo;
    drm_intel_bo    *seqno_bo;
    ULONG           *ring_virt;
    ULONG           *hws_virt;
    ULONG           *seqno_virt;
    ULONG            ring_size;
    ULONG            ring_ggtt;
    ULONG            hws_ggtt;
    ULONG            seqno_ggtt;
    ULONG            tail;
    ULONG            seqno;
    BOOL             ready;

    /* Execlists / logical ring context mode. */
    BOOL             execlists;
    ULONG            head;          /* where the engine should next start */
    BOOL             force_restore; /* force a full context reload this submit */
    ULONG            ctx_id;
    ULONG            last_hw_ctx;   /* last iris hw_ctx_id submitted on this LRC */
    ULONG            submit_count;  /* submissions on the current context */
    drm_intel_bo    *ctx_bo;
    ULONG           *ctx_virt;
    ULONG            ctx_ggtt;
    ULONG           *reg_state;
    BOOL             reg_state_dirty_all; /* whole LRC state not yet written back */
    unsigned long long lrc_desc;
    drm_intel_bo    *ppgtt_bo;      /* page-table BO for the context PPGTT */
    unsigned long long ppgtt_phys;  /* physical address of the PML4 */

    /* Byte range of the ring written by the submission currently being issued.
     * flush_wrap means the tail was filled with NOOPs up to the end of the
     * ring, so both [flush_start, ring_end) and [0, flush_end) were written.
     * The submit path flushes only this range (instead of the whole ring) so
     * the engine still sees exactly the dwords it will fetch. */
    ULONG            flush_start;
    ULONG            flush_end;
    BOOL             flush_wrap;
} IntelHDRing;

static IntelHDRing g_rings[INTEL_RING_COUNT];

/* Additional logical render contexts (iris hw_ctx_id -> one LRC each).  The
 * default context lives in g_rings[INTEL_RING_RCS]; slots here are for the
 * other windows.  The engine-global HWS/CSB page stays in g_rings[RCS]. */
#define INTEL_LRC_MAX 8
static IntelHDRing  g_lrc[INTEL_LRC_MAX];
static IntelHDRing *g_cur_lrc = NULL;
#if INTEL_ASYNC_TEST || INTEL_ASYNC_SUBMIT
static int g_ring_async;
#endif

static IntelHDRing *ring_active(ULONG engine)
{
    if (engine == INTEL_RING_RCS && g_cur_lrc)
        return g_cur_lrc;
    return &g_rings[engine];
}

/*
 * Remove iris's trailing MI_BATCH_BUFFER_END (and any dwords after it) so the
 * ring continues to our appended breadcrumb. iris's END is not always the final
 * dword within batch_len (occasionally a dword follows it), so the plain "last
 * dword is END" test misses it and the engine stops at the END, never running
 * the breadcrumb. The scan is bounded to the last few dwords so that command
 * *data* that happens to equal MI_BATCH_BUFFER_END elsewhere in the batch is
 * not mistaken for the end (that bug broke glinfo).
 */
static ULONG strip_batch_end(const ULONG *src, ULONG dw)
{
    while (dw > 1 && src[dw - 1] == MI_NOOP)
        dw--;
    if (dw > 1 && src[dw - 1] == MI_BATCH_BUFFER_END)
        dw--;
    return dw;
}

/*
 * Find the last MI_BATCH_BUFFER_END in the final 64 dwords and return its
 * index (the END itself is excluded from the body).  iris occasionally puts a
 * data dword after the END ("... END, data" at dw-2), so a plain "last dword"
 * check misses it.  Returning the END index lets the execlists submit replace
 * the END with its own flush + breadcrumb + END tail.
 */
static ULONG find_batch_end(const ULONG *src, ULONG dw)
{
    ULONG i, lo;
    if (dw < 1)
        return dw;
    lo = dw > 64 ? dw - 64 : 0;
    for (i = dw; i > lo; i--)
        if (src[i - 1] == MI_BATCH_BUFFER_END)
            return i - 1;   /* index of the END */
    return dw;              /* no END: use the whole batch */
}

/*
 * Dump every 3DPRIMITIVE's draw parameters (Gen9 layout:
 * DW1[5:0]=topology, DW2=VertexCountPerInstance, DW3=StartVertexLocation,
 * DW4=InstanceCount). Scanning for the 0x7b00 opcode avoids having to decode
 * every command's DWord-Length. Bounded to the first few draws per batch.
 */
static void dump_draws(const char *name, const ULONG *d, ULONG dw)
{
    ULONG j; int n = 0;
    for (j = 0; j + 6 < dw; j++)
    {
        if ((d[j] & 0xffff0000) == 0x7b000000)
        {
            bug("[IntelHD ring] %s DRAW topo=%lu vcount=%lu startvert=%lu "
                "icount=%lu d0=%08lx\n", name, d[j + 1] & 0x3f,
                d[j + 2], d[j + 3], d[j + 4], d[j]);
            if (++n >= 6)
                break;
        }
    }
}

/*
 * Decode the Gen9 3DSTATE_* commands (DW0 top byte 0x78, sub-opcode in
 * bits[23:16]) that govern geometry: depth buffer, VF topology, vertex
 * buffers, VS/PS/SF/SBE, viewport/scissor/binding-table pointers. Prints each
 * command's raw dwords (DWordLength+2) so the fields can be read against
 * gen9.xml. Bounded.
 */
static const char *state_name(ULONG sub)
{
    switch (sub)
    {
    case 0x00050000: return "3DSTATE_DEPTH_BUFFER";
    case 0x00070000: return "3DSTATE_HIER_DEPTH_BUFFER";
    case 0x00080000: return "3DSTATE_VERTEX_BUFFERS";
    case 0x00090000: return "3DSTATE_VERTEX_ELEMENTS";
    case 0x000a0000: return "3DSTATE_INDEX_BUFFER";
    case 0x000b0000: return "3DSTATE_VF_STATISTICS";
    case 0x000c0000: return "3DSTATE_VF";
    case 0x000e0000: return "3DSTATE_CC_STATE_POINTERS";
    case 0x000f0000: return "3DSTATE_SCISSOR";
    case 0x00100000: return "3DSTATE_VS";
    case 0x00110000: return "3DSTATE_HS";
    case 0x00120000: return "3DSTATE_TE";
    case 0x00130000: return "3DSTATE_SF";
    case 0x00140000: return "3DSTATE_WM";
    case 0x00150000: return "3DSTATE_CONSTANT_VS";
    case 0x00160000: return "3DSTATE_CONSTANT_HS";
    case 0x00170000: return "3DSTATE_CONSTANT_DS";
    case 0x00180000: return "3DSTATE_CONSTANT_GS";
    case 0x00190000: return "3DSTATE_CONSTANT_PS";
    case 0x001a0000: return "3DSTATE_SO_BUFFER";
    case 0x001c0000: return "3DSTATE_GS";
    case 0x001e0000: return "3DSTATE_PS_EXTRA";
    case 0x001f0000: return "3DSTATE_SBE";
    case 0x00200000: return "3DSTATE_PS_BLEND";
    case 0x00210000: return "3DSTATE_VIEWPORT_SF_CLIP";
    case 0x00220000: return "3DSTATE_VIEWPORT_CC";
    case 0x00230000: return "3DSTATE_BLEND";
    case 0x00240000: return "3DSTATE_BLEND_PTRS";
    case 0x00250000: return "3DSTATE_DEPTH_STENCIL_PTRS";
    case 0x00260000: return "3DSTATE_BTPTR_VS";
    case 0x00270000: return "3DSTATE_PS";
    case 0x00280000: return "3DSTATE_PS_EXTRA2";
    case 0x00490000: return "3DSTATE_WM_HZ_OP";
    case 0x004b0000: return "3DSTATE_VF_TOPOLOGY";
    case 0x004c0000: return "3DSTATE_WM_CHROMA_KEY";
    case 0x00410000: return "3DSTATE_CPS_PTRS";
    case 0x00500000: return "3DSTATE_WM_DEPTH_STENCIL";
    case 0x00510000: return "3DSTATE_SBE_SWIZ";
    default: return NULL;
    }
}

static void dump_state(const char *name, const ULONG *d, ULONG dw)
{
    ULONG j;
    int n = 0;
    for (j = 0; j + 2 < dw && n < 64; j++)
    {
        ULONG sub = d[j] & 0x00ff0000;
        const char *nm;
        ULONG len, k;
        if ((d[j] & 0xff000000) != 0x78000000)
            continue;
        nm = state_name(sub);
        if (nm == NULL)
            continue;
        len = (d[j] & 0xff) + 2;
        if (j + len > dw) len = dw - j;
        bug("[IntelHD ring] %s STATE %s @%lu len=%lu\n", name, nm, j, len);
        for (k = 0; k < len && k < 12; k += 4)
            bug("[IntelHD ring] %s   +%lu: %08lx %08lx %08lx %08lx\n", name, k,
                j+k+0 < dw ? d[j+k+0] : 0, j+k+1 < dw ? d[j+k+1] : 0,
                j+k+2 < dw ? d[j+k+2] : 0, j+k+3 < dw ? d[j+k+3] : 0);
        /* Extra decode for depth/HiZ surfaces. */
        if (sub == 0x00050000 && len >= 4)
            bug("[IntelHD ring] %s   DEPTH base=0x%08lx%08lx hz=%lu "
                "pitch=%lu w=%lu h=%lu fmt=%lu\n", name,
                d[j+3], d[j+2],
                (d[j+1] >> 22) & 1, (d[j+1] >> 0) & 0x3ffff,
                ((d[j+4] >> 4) & 0x3fff) + 1, ((d[j+4] >> 18) & 0x3fff) + 1,
                (d[j+1] >> 18) & 7);
        if (sub == 0x00070000 && len >= 4)
            bug("[IntelHD ring] %s   HIERZ base=0x%08lx%08lx pitch=%lu\n",
                name, d[j+3], d[j+2], d[j+1] & 0x3ffff);
        j += len - 1;
        n++;
    }
}

/*
 * Raw hex dump of a whole batch so the GPU-visible state commands (depth
 * buffer, surface state, viewport/scissor pointers, VF topology, VS/PS) can be
 * decoded offline (gen9.xml). Bounded so one batch does not flood the log.
 */
static void dump_batch_raw(const char *name, const ULONG *d, ULONG dw)
{
    ULONG j;
    ULONG n = dw < 1400 ? dw : 1400;
    bug("[IntelHD ring] %s RAW batch dw=%lu (%lu shown)\n", name, dw, n);
    for (j = 0; j < n; j += 8)
    {
        bug("[IntelHD ring] %s %04lu: %08lx %08lx %08lx %08lx %08lx %08lx "
            "%08lx %08lx\n", name, j,
            j+0 < n ? d[j+0] : 0, j+1 < n ? d[j+1] : 0,
            j+2 < n ? d[j+2] : 0, j+3 < n ? d[j+3] : 0,
            j+4 < n ? d[j+4] : 0, j+5 < n ? d[j+5] : 0,
            j+6 < n ? d[j+6] : 0, j+7 < n ? d[j+7] : 0);
    }
}

/* Per-context PPGTT page-table state.  iris uses one GEM context (and thus a
 * distinct GPU address space) per GL window; the AROS HIDD shares one LRC and
 * the Mesa bufmgr, so each hw_ctx_id gets its own page tables here.  The LRC's
 * PDP0 is switched per submit. */
#define PPGTT_MAX_PAGES 8192
#define PPGTT_MAP_CACHE 8192
#define PPGTT_PPM_HASH 16384
#define PPGTT_CTX_MAX 8

struct ihd_ppctx
{
    BOOL             used;
    ULONG            id;
    uint32_t         gem_handle;
    unsigned long long *virt;
    unsigned long long  phys;
    ULONG            pages;
    ULONG            next_page;
    int              dirty;
    int              gtt_flush;
    struct { unsigned long long va, pa, size; } ppm[PPGTT_MAP_CACHE];
    int              ppm_n;
    int              ppm_hash[PPGTT_PPM_HASH];
    ULONG            dirty_map[PPGTT_MAX_PAGES / 32];
};

static struct ihd_ppctx g_ppctx[PPGTT_CTX_MAX];
static struct ihd_ppctx *g_cur_ppgtt;

#define g_ppgtt_virt        (g_cur_ppgtt->virt)
#define g_ppgtt_phys        (g_cur_ppgtt->phys)
#define g_ppgtt_pages       (g_cur_ppgtt->pages)
#define g_ppgtt_next_page   (g_cur_ppgtt->next_page)
#define g_ppm               (g_cur_ppgtt->ppm)
#define g_ppm_n             (g_cur_ppgtt->ppm_n)
#define g_ppm_hash          (g_cur_ppgtt->ppm_hash)
#define g_ppgtt_dirty       (g_cur_ppgtt->dirty)
#define g_gtt_flush_needed  (g_cur_ppgtt->gtt_flush)
#define g_ppgtt_dirty_map   (g_cur_ppgtt->dirty_map)

static unsigned ppm_hash_slot(unsigned long long va)
{
    return (unsigned)(((va >> 12) ^ (va >> 28)) & (PPGTT_PPM_HASH - 1));
}
static void ppm_hash_reset(void)
{
    memset(g_ppm_hash, 0, sizeof(g_ppm_hash));
}
static int ppm_find_va(unsigned long long va)
{
    unsigned k = ppm_hash_slot(va);
    while (g_ppm_hash[k])
    {
        int idx = g_ppm_hash[k] - 1;
        if (g_ppm[idx].va == va)
            return idx;
        k = (k + 1) & (PPGTT_PPM_HASH - 1);
    }
    return -1;
}
static void ppm_hash_add(unsigned long long va, int idx)
{
    unsigned k = ppm_hash_slot(va);
    while (g_ppm_hash[k])
    {
        if (g_ppm_hash[k] - 1 == idx)
            return;
        k = (k + 1) & (PPGTT_PPM_HASH - 1);
    }
    g_ppm_hash[k] = idx + 1;
}

static ULONG g_pipe_screens;
void intelhd_ring_set_pipe_screens(ULONG n)
{
    g_pipe_screens = n;
}
/* Fresh ctx_id handed to each hang-recovery rebuild (sec 96/97): rebuilding a
 * context under the same ctx_id can be seen by the GPU as "already loaded". */
static ULONG g_recovery_ctxid = 2;

/* Defined later. */
static unsigned long long build_ppgtt(struct IntelHDCardData *carddata,
    struct ihd_ppctx *c);

/* Physical (== CPU) address for a softpin VA recorded in g_ppm, or 0. */
static unsigned long long ppm_lookup(unsigned long long va)
{
    int k;
    for (k = 0; k < g_ppm_n; k++)
        if (va >= g_ppm[k].va && va < g_ppm[k].va + g_ppm[k].size)
            return g_ppm[k].pa + (va - g_ppm[k].va);
    return 0;
}

/*
 * Dump the vertex-shader constant buffer bound by 3DSTATE_CONSTANT_VS so we can
 * see whether the matrices/light the VS uses are sane (Gen9 layout: DW1/DW2 =
 * four 16-bit Read Lengths; DW3.. = four 64-bit buffer addresses).
 */
static void dump_vs_constants(const char *name, const ULONG *d, ULONG dw)
{
    ULONG i;
    int n = 0;
    for (i = 0; i + 11 <= dw && n < 4; i++)
    {
        if ((d[i] & 0xffff0000) == 0x78150000)
        {
            ULONG len[4];
            unsigned long long a[4];
            int b;
            len[0] = d[i + 1] & 0xffff; len[1] = d[i + 1] >> 16;
            len[2] = d[i + 2] & 0xffff; len[3] = d[i + 2] >> 16;
            for (b = 0; b < 4; b++)
                a[b] = ((unsigned long long)d[i + 4 + 2 * b] << 32) |
                       d[i + 3 + 2 * b];
            bug("[IntelHD ring] %s CONST_VS dw0=%08lx len=%lx/%lx/%lx/%lx "
                "a=0x%llx,0x%llx,0x%llx,0x%llx\n", name, d[i],
                len[0], len[1], len[2], len[3], a[0], a[1], a[2], a[3]);
            for (b = 0; b < 4; b++)
            {
                unsigned long long pa = len[b] ? ppm_lookup(a[b]) : 0;
                if (pa)
                {
                    const float *f = (const float *)(unsigned long)pa;
                    char _c0[160], _c1[160];
                    /* AROS kprintf() stubs isinf()==1 (all finite floats print
                     * as +/-inf) -> format via libc snprintf. */
                    snprintf(_c0, sizeof(_c0), "%f %f %f %f | %f %f %f %f",
                             (double)f[0], (double)f[1], (double)f[2],
                             (double)f[3], (double)f[4], (double)f[5],
                             (double)f[6], (double)f[7]);
                    snprintf(_c1, sizeof(_c1), "%f %f %f %f | %f %f %f %f",
                             (double)f[8], (double)f[9], (double)f[10],
                             (double)f[11], (double)f[12], (double)f[13],
                             (double)f[14], (double)f[15]);
                    bug("[IntelHD ring] %s   buf%u c[0..7]  = %s\n",
                        name, b, _c0);
                    bug("[IntelHD ring] %s   buf%u c[8..15] = %s\n",
                        name, b, _c1);
                }
            }
            n++;
        }
    }
}

/* Software CSB read pointer, per engine (Linux process_csb). On Gen8/9 the
 * context-status events live in the HWS page; the engine advances the write
 * pointer (dword 0x1f) and the driver consumes entries up to it. */
static ULONG               g_csb_head[INTEL_RING_COUNT];

/* Rolling history of recent submits, dumped on a timeout to see what changes
 * at the boundary. */
#define INTEL_RING_HIST 32
struct intelhd_ring_hist
{
    ULONG seq, el_lo, el_hi, csb_wr, tail;
};
static struct intelhd_ring_hist g_hist[INTEL_RING_HIST];
static unsigned             g_hist_n;

/* ------------------------------------------------------------------------- */
/* Low-level helpers                                                         */
/* ------------------------------------------------------------------------- */

static ULONG ring_read(struct IntelHDCardData *cd, ULONG reg)
{
    return INTEL_READ(cd, reg);
}

static void ring_write(struct IntelHDCardData *cd, ULONG reg, ULONG val)
{
    INTEL_WRITE(cd, reg, val);
}

static BOOL ring_fw_get_domain(struct IntelHDCardData *cd, ULONG set_reg, ULONG ack_reg)
{
    ULONG i;
    int pass;

    for (i = 0; i < 10000; i++)
        if (!(ring_read(cd, ack_reg) & FORCEWAKE_KERNEL))
            break;

    ring_write(cd, set_reg, MASKED_BIT_ENABLE(FORCEWAKE_KERNEL));
    for (i = 0; i < 100000; i++)
        if (ring_read(cd, ack_reg) & FORCEWAKE_KERNEL)
            return TRUE;

    for (pass = 1; pass < 10; pass++)
    {
        ULONG j;
        for (j = 0; j < 10000; j++)
            if (!(ring_read(cd, ack_reg) & FORCEWAKE_KERNEL_FALLBACK))
                break;
        ring_write(cd, set_reg, MASKED_BIT_ENABLE(FORCEWAKE_KERNEL_FALLBACK));
        for (j = 0; j < 10000; j++)
            if (ring_read(cd, ack_reg) & FORCEWAKE_KERNEL_FALLBACK)
                break;
        if (ring_read(cd, ack_reg) & FORCEWAKE_KERNEL)
        {
            ring_write(cd, set_reg, MASKED_BIT_DISABLE(FORCEWAKE_KERNEL_FALLBACK));
            return TRUE;
        }
        ring_write(cd, set_reg, MASKED_BIT_DISABLE(FORCEWAKE_KERNEL_FALLBACK));
    }
    return FALSE;
}

static void ring_forcewake_get(struct IntelHDCardData *cd)
{
    BOOL r = ring_fw_get_domain(cd, FORCEWAKE_RENDER_GEN9,
                                FORCEWAKE_ACK_RENDER_GEN9);
    BOOL b = ring_fw_get_domain(cd, FORCEWAKE_BLITTER_GEN9,
                                FORCEWAKE_ACK_BLITTER_GEN9);
    D(bug("[IntelHD ring] forcewake: render=%s blitter=%s\n",
        r ? "OK" : "FAIL", b ? "OK" : "FAIL"));
}

static void ring_forcewake_put(struct IntelHDCardData *cd)
{
    ring_write(cd, FORCEWAKE_RENDER_GEN9, MASKED_BIT_DISABLE(FORCEWAKE_KERNEL));
    ring_write(cd, FORCEWAKE_BLITTER_GEN9, MASKED_BIT_DISABLE(FORCEWAKE_KERNEL));
}

static int ring_alloc(struct IntelHDCardData *cd, const char *name, ULONG size,
    drm_intel_bo **bo_out, ULONG *ggtt_out, ULONG **virt_out)
{
    drm_intel_bo *bo = drm_intel_bo_alloc(cd->bufmgr, name, size, 4096);
    if (!bo)
        return -1;
    if (drm_intel_gem_bo_map_gtt(bo))
    {
        drm_intel_bo_unreference(bo);
        return -1;
    }
    *bo_out = bo;
    *ggtt_out = (ULONG)bo->offset64;
    *virt_out = (ULONG *)bo->virtual;
    if (!*ggtt_out || !*virt_out)
        return -1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

int intelhd_ring_init(struct IntelHDCardData *carddata, ULONG engine)
{
    IntelHDRing *r;
    ULONG base;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = &g_rings[engine];
    if (r->ready)
    {
        if (!r->execlists)
            return 0;
        /* Was brought up in execlists mode: tear down and re-init as legacy. */
        intelhd_ring_fini(carddata, engine);
        r = &g_rings[engine];
    }
    if (!carddata || !carddata->mmio || !carddata->bufmgr)
        return -1;

    base = ring_engines[engine].mmio_base;
    memset(r, 0, sizeof(*r));
    r->cd = carddata;
    r->mmio_base = base;
    r->name = ring_engines[engine].name;
    r->ring_size = RING_SIZE;

    if (ring_alloc(carddata, "ring", RING_SIZE, &r->ring_bo,
                   &r->ring_ggtt, &r->ring_virt) ||
        ring_alloc(carddata, "hws", 4096, &r->hws_bo,
                   &r->hws_ggtt, &r->hws_virt) ||
        ring_alloc(carddata, "seqno", 4096, &r->seqno_bo,
                   &r->seqno_ggtt, &r->seqno_virt))
    {
        bug("[IntelHD ring] %s init: BO alloc/map failed\n", r->name);
        return -1;
    }

    memset(r->ring_virt, 0, RING_SIZE);
    memset(r->hws_virt, 0, 4096);
    memset(r->seqno_virt, 0, 4096);

    ring_forcewake_get(carddata);

    /* HWS status page. */
    ring_write(carddata, RING_HWS_PGA(base), r->hws_ggtt);
    ring_write(carddata, RING_HWSTAM(base), ~0u);

    /* Legacy ring mode: run-list OFF, STOP_RING released. */
    ring_write(carddata, RING_MODE_GEN7(base),
        MASKED_BIT_DISABLE(GFX_RUN_LIST_ENABLE));
    ring_write(carddata, RING_MI_MODE(base), MASKED_BIT_DISABLE(STOP_RING));

    /* Program the legacy ring. */
    ring_write(carddata, RING_HEAD(base), 0);
    ring_write(carddata, RING_TAIL(base), 0);
    ring_write(carddata, RING_START(base), r->ring_ggtt);
    ring_write(carddata, RING_CTL(base), RING_CTL_SIZE(RING_SIZE) | RING_VALID);

    r->tail = 0;
    r->seqno = 0;
    r->force_restore = TRUE;   /* first submit after (re)init loads the LRC */
    r->ready = TRUE;

    bug("[IntelHD ring] %s init: ring=0x%08lx hws=0x%08lx seqno=0x%08lx "
        "CTL=0x%08lx MI_MODE=0x%08lx MODE=0x%08lx\n",
        r->name, r->ring_ggtt, r->hws_ggtt, r->seqno_ggtt,
        ring_read(carddata, RING_CTL(base)),
        ring_read(carddata, RING_MI_MODE(base)),
        ring_read(carddata, RING_MODE_GEN7(base)));

    /* Do NOT hold forcewake across calls: the display mode set is sensitive to
     * the GT forcewake state on the PC (DP). Release it now. */
    ring_forcewake_put(carddata);
    return 0;
}

int intelhd_ring_fini(struct IntelHDCardData *carddata, ULONG engine)
{
    IntelHDRing *r;
    drm_intel_bo *keep_ppgtt = NULL;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = &g_rings[engine];
    if (!r->ready)
        return 0;

    /* Keep the 32 MB PPGTT page-table BO across re-inits: reallocating it on
     * every recovery attempt burned the 256 MB GTT aperture.  build_ppgtt()
     * reuses it and rebuilds the tables. */
    keep_ppgtt = r->ppgtt_bo;
    if (r->ctx_bo)   drm_intel_bo_unreference(r->ctx_bo);
    if (r->seqno_bo) drm_intel_bo_unreference(r->seqno_bo);
    if (r->hws_bo)   drm_intel_bo_unreference(r->hws_bo);
    if (r->ring_bo)  drm_intel_bo_unreference(r->ring_bo);
    /* Keep the PPGTT globals too: the page tables stay live and are reused
     * by the next init_execlists(). */
    memset(r, 0, sizeof(*r));
    r->ppgtt_bo = keep_ppgtt;
    return 0;
}

/* Defined in the execlists section below. */
static int intelhd_ring_execlists_submit_dwords(struct IntelHDCardData *carddata,
    ULONG engine, const ULONG *src, ULONG dw, int retry);

/*
 * Core submit: copy `dw` dwords of the batch (already stripped of a trailing
 * MI_BATCH_BUFFER_END) into the ring, append a breadcrumb, advance RING_TAIL,
 * wait for the breadcrumb. Returns 0 on completion.
 */
static int intelhd_ring_submit_dwords(struct IntelHDCardData *carddata, ULONG engine,
    const ULONG *src, ULONG dw)
{
    IntelHDRing *r;
    ULONG base;
    ULONG i, start, end, seq;
    volatile ULONG *sq;
    int rc;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = ring_active(engine);
    if (!r->ready || !src || dw < 1)
        return -1;
    if (r->execlists)
        return intelhd_ring_execlists_submit_dwords(carddata, engine, src, dw, 0);
    base = r->mmio_base;

    /*
     * Drop the trailing MI_BATCH_BUFFER_END so the ring keeps running to the
     * breadcrumb. The emitter may pad the batch with MI_NOOP when the length
     * is odd, so skip trailing NOOPs first, then drop the END. (Missing this
     * made every real 2D batch stop before the breadcrumb -> submit timeout.)
     */
    dw = strip_batch_end(src, dw);

    if (r->tail + dw * 4 + 8 > RING_CTL_SIZE(r->ring_size))
        r->tail = 0;

    start = r->tail;
    {
        ULONG *p = (ULONG *)((UBYTE *)r->ring_virt + start);
        for (i = 0; i < dw; i++)
            *p++ = src[i];
        seq = ++r->seqno;
        /* No MI_STORE breadcrumb: the GGTT store occasionally failed to land
         * (HEAD had reached the end) and then the engine stopped accepting
         * work.  Completion is detected by polling the ring HEAD register. */
        end = start + dw * 4;
        if (end & 7)
        {
            *p++ = MI_NOOP;
            end += 4;
        }
    }

    r->tail = end;
    r->seqno_virt[0] = 0;
    __asm__ __volatile__("mfence" ::: "memory");

    /* RING_TAIL is forcewake-protected: raise, write, release (don't hold it
     * across the display path). */
    ring_forcewake_get(carddata);
    if (g_gtt_flush_needed)
    {
        arosdrm_gtt_invalidate();
        g_gtt_flush_needed = 0;
    }
    ring_write(carddata, RING_TAIL(base), end);
    ring_forcewake_put(carddata);

    rc = -1;
    sq = r->seqno_virt;   /* kept for timeout diagnostics */
    for (i = 0; i < 1000000; i++)
    {
        if ((ring_read(carddata, RING_HEAD(base)) & RING_HEAD_OFFSET_MASK) ==
            (end & RING_HEAD_OFFSET_MASK))
        {
            rc = 0;
            break;
        }
        /* Let other tasks (e.g. a second GL window doing its first-draw
         * texture/shader/display-list work) run while the cube's synchronous
         * submit spins on the GPU.  Without this the other task can starve
         * until this window closes. */
    }

    if (rc != 0)
    {
        ULONG *d = (ULONG *)((UBYTE *)r->ring_virt + start);
        ULONG n = dw < 8 ? dw : 8;
        bug("[IntelHD ring] %s submit: TIMEOUT seq=%lu HEAD=0x%08lx TAIL=0x%08lx "
            "seqno_virt=0x%08lx dw=%lu\n",
            r->name, seq, ring_read(carddata, RING_HEAD(base)),
            ring_read(carddata, RING_TAIL(base)), sq[0], dw);
        bug("[IntelHD ring] %s batch[0..%lu]= %08lx %08lx %08lx %08lx "
            "%08lx %08lx %08lx %08lx\n", r->name, n,
            n > 0 ? d[0] : 0, n > 1 ? d[1] : 0, n > 2 ? d[2] : 0, n > 3 ? d[3] : 0,
            n > 4 ? d[4] : 0, n > 5 ? d[5] : 0, n > 6 ? d[6] : 0, n > 7 ? d[7] : 0);
    }

    return rc;
}

int intelhd_ring_submit(struct IntelHDCardData *carddata, ULONG engine,
    drm_intel_bo *batch_bo, ULONG batch_bytes)
{
    if (!batch_bo || !batch_bo->virtual)
        return -1;
    return intelhd_ring_submit_dwords(carddata, engine,
        (const ULONG *)batch_bo->virtual, (batch_bytes + 3) / 4);
}

int intelhd_ring_submit_buf(struct IntelHDCardData *carddata, ULONG engine,
    const void *batch, ULONG batch_bytes)
{
    if (!batch)
        return -1;
    return intelhd_ring_submit_dwords(carddata, engine,
        (const ULONG *)batch, (batch_bytes + 3) / 4);
}

/*
 * Submit a batch BO via MI_BATCH_BUFFER_START (the standard execbuffer model)
 * instead of inline in the ring: the ring runs MI_BATCH_BUFFER_START (to the
 * batch BO), then the breadcrumb, then END. The batch BO must already hold the
 * commands (a trailing MI_BATCH_BUFFER_END is appended here).
 */
int intelhd_ring_submit_batch(struct IntelHDCardData *carddata, ULONG engine,
    drm_intel_bo *batch_bo, ULONG batch_bytes)
{
    IntelHDRing *r;
    ULONG base, batch_ggtt, seq, i, start, end;
    ULONG *p;
    volatile ULONG *sq;
    int rc;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = ring_active(engine);
    if (!r->ready || !batch_bo || !batch_bo->virtual)
        return -1;
    base = r->mmio_base;
    batch_ggtt = (ULONG)batch_bo->offset64;

    {
        ULONG *b = (ULONG *)batch_bo->virtual;
        ULONG dw = (batch_bytes + 3) / 4;
        b[dw] = MI_BATCH_BUFFER_END;
        __asm__ __volatile__("mfence" ::: "memory");
    }

    if (r->tail + 8 * 4 + 8 > r->ring_size)
        r->tail = 0;
    start = r->tail;
    p = (ULONG *)((UBYTE *)r->ring_virt + start);
    *p++ = MI_BATCH_BUFFER_START_GEN8;   /* GGTT batch = privileged */
    *p++ = batch_ggtt;
    *p++ = 0;
    seq = ++r->seqno;
    *p++ = MI_STORE_DWORD_IMM_GEN4 | MI_USE_GGTT;
    *p++ = r->seqno_ggtt;
    *p++ = 0;
    *p++ = seq;
    *p++ = MI_BATCH_BUFFER_END;
    end = start + 8 * 4;
    if (end & 7) { *p++ = MI_NOOP; end += 4; }
    r->tail = end;
    r->seqno_virt[0] = 0;
    __asm__ __volatile__("mfence" ::: "memory");

    ring_forcewake_get(carddata);
    ring_write(carddata, RING_TAIL(base), end);
    ring_forcewake_put(carddata);

    rc = -1;
    sq = r->seqno_virt;
    for (i = 0; i < 2000000; i++)
        if (sq[0] == seq) { rc = 0; break; }
    if (rc != 0)
        bug("[IntelHD ring] %s submit_batch: TIMEOUT seq=%lu HEAD=0x%08lx TAIL=0x%08lx\n",
            r->name, seq, ring_read(carddata, RING_HEAD(base)),
            ring_read(carddata, RING_TAIL(base)));
    return rc;
}

int intelhd_ring_wait(struct IntelHDCardData *carddata, ULONG engine, ULONG timeout)
{
    IntelHDRing *r;
    ULONG i;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = ring_active(engine);
    if (!r->ready)
        return -1;
    {
        volatile ULONG *sq = r->seqno_virt;
        for (i = 0; i < timeout; i++)
            if (sq[0] == r->seqno)
                return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Execlists / logical ring context (Gen8/9)                                 */
/* ------------------------------------------------------------------------- */

static inline unsigned long long ring_rdtsc(void)
{
    unsigned int lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | lo;
}

/* Invalidate/write back a CPU range without a fence (batch several and fence
 * once).  Both ends are rounded down to cache-line starts so the line holding
 * the first byte and the line holding the LAST byte are both flushed even when
 * the range is not 64-byte aligned (the ring batches are 4-byte aligned). */
static void ring_clflush_range(void *addr, ULONG size)
{
    IPTR a, e;

    if (!size)
        return;
    a = (IPTR)addr & ~(IPTR)63;
    e = ((IPTR)addr + size - 1) & ~(IPTR)63;
    for (; a <= e; a += 64)
        arosdrm_clflush((char *)a);
}

/* Flush a CPU range to memory so the GPU (reading via the GTT) sees it. */
static void ring_flush_range(void *addr, ULONG size)
{
    ring_clflush_range(addr, size);
    __asm__ __volatile__("mfence" ::: "memory");
}

static void ctx_reg(ULONG *regs, ULONG pos, ULONG reg, ULONG val)
{
    regs[pos + 0] = reg;
    regs[pos + 1] = val;
}

/*
 * Build a minimal valid Gen8 4-level (48-bit) PPGTT: an identity map of the
 * low 16 GB using 2 MiB pages. Linux always runs an execlists context with a
 * non-NULL PPGTT; the handoff's GGTT-only context (PDP = 0) is the prime
 * suspect for the engine refusing to fetch the context.
 *
 * Layout (physical, AROS identity-mapped so virtual == physical):
 *   page 0      : PML4 (entry 0 -> PDP)
 *   page 1      : PDP  (entries 0..15 -> PD n)
 *   pages 2..17 : PD n (512 x 2 MiB page entries, identity)
 * PPGTT page-table pointers are physical addresses. Returns the PML4 physical
 * address (0 on failure).
 */
static unsigned long long build_ppgtt(struct IntelHDCardData *carddata,
    struct ihd_ppctx *c)
{
    const ULONG pages = PPGTT_MAX_PAGES;   /* 32 MiB of page tables (bump allocated) */
    unsigned long long *v;
    int fresh = (c->virt == NULL);

    (void)carddata;

    if (!c->virt)
    {
        /* Private BO: no GTT aperture window - the GPU reaches these page
         * tables by physical address through PDP0, so one 32 MB window per
         * context would exhaust the 256 MB aperture. */
        c->virt = (unsigned long long *)arosdrm_alloc_private(
            pages * 4096, &c->gem_handle);
        if (!c->virt)
            return 0;
    }

    v = c->virt;

    g_ppgtt_virt = v;
    g_ppgtt_phys = (unsigned long long)(IPTR)v;
    g_ppgtt_pages = pages;

    if (fresh)
    {
        memset(v, 0, pages * 4096);      /* empty PML4: map on demand */
        g_ppgtt_next_page = 1;           /* page 0 = PML4 */
        g_ppm_n = 0;                     /* tables were wiped */
        ppm_hash_reset();
        ring_flush_range(v, pages * 4096);
        memset(g_ppgtt_dirty_map, 0, sizeof(g_ppgtt_dirty_map));
        c->dirty = 1;                    /* flush TLB once for the new AS */
    }
    /* On reuse after a re-init, keep the existing page tables (and the
     * bump pointer): the 512-entry replay cache cannot restore every VA a
     * long-running iris client uses, so wiping them made the GPU fault at
     * the first missing mapping after recovery. */

    return g_ppgtt_phys;
}

#define PRIMARY_CTX_MAX 16
static ULONG g_primary_ctx[PRIMARY_CTX_MAX];
static int   g_primary_n;

static BOOL primary_has(ULONG id)
{
    int i;
    for (i = 0; i < g_primary_n; i++)
        if (g_primary_ctx[i] == id)
            return TRUE;
    return FALSE;
}

static void primary_add(ULONG id)
{
    if (!id || primary_has(id) || g_primary_n >= PRIMARY_CTX_MAX)
        return;
    g_primary_ctx[g_primary_n++] = id;
}

static void primary_remove(ULONG id)
{
    int i;

    for (i = 0; i < g_primary_n; i++)
    {
        if (g_primary_ctx[i] == id)
        {
            g_primary_ctx[i] = g_primary_ctx[--g_primary_n];
            return;
        }
    }
}

static void primary_clear(void)
{
    g_primary_n = 0;
}

static BOOL lrc_is_extra(ULONG id)
{
    int i;

    for (i = 0; i < INTEL_LRC_MAX; i++)
        if (g_lrc[i].ready && g_lrc[i].ctx_id == id)
            return TRUE;
    return FALSE;
}

/* Select (or lazily create) the PPGTT for an iris hardware context id.
 *
 * Single-window fast path (the pre-multi-LRC behaviour): all iris GEM
 * contexts of the first/only window share the default LRC's page tables.
 * Only contexts that were created while a second window existed (and thus
 * already have an extra LRC) keep a private address space. */
static struct ihd_ppctx *
ppgtt_get(struct IntelHDCardData *carddata, ULONG id)
{
    int i, free_slot = -1;

    if (!id)
        id = 1;
    /* First/only window: alias every context to the default PPGTT and remember
     * it as primary.  Primary ids stay aliased even after a second window
     * opens, otherwise the first window would migrate to a new LRC/PPGTT
     * mid-app and its next batch would start from the wrong context state. */
    if (id != 1 && !lrc_is_extra(id))
    {
        if (primary_has(id))
            id = 1;
        else if (g_pipe_screens <= 1)
        {
            primary_add(id);
            id = 1;
        }
    }

    for (i = 0; i < PPGTT_CTX_MAX; i++)
    {
        if (g_ppctx[i].used && g_ppctx[i].id == id)
        {
            g_cur_ppgtt = &g_ppctx[i];
            return g_cur_ppgtt;
        }
        if (!g_ppctx[i].used && free_slot < 0)
            free_slot = i;
    }

    if (free_slot < 0)
    {
        bug("[IntelHD ppgtt] context table full (id=%lu)\n", (unsigned long)id);
        return NULL;
    }

    memset(&g_ppctx[free_slot], 0, sizeof(g_ppctx[free_slot]));
    g_ppctx[free_slot].used = TRUE;
    g_ppctx[free_slot].id = id;
    g_cur_ppgtt = &g_ppctx[free_slot];
    if (!build_ppgtt(carddata, &g_ppctx[free_slot]))
    {
        g_ppctx[free_slot].used = FALSE;
        g_cur_ppgtt = NULL;
        return NULL;
    }
    bug("[IntelHD ppgtt] context %lu page tables @ phys=0x%llx\n",
        (unsigned long)id, g_ppgtt_phys);
    return g_cur_ppgtt;
}

static unsigned long long *ppgtt_page_ptr(unsigned long long phys)
{
    return &g_ppgtt_virt[(phys - g_ppgtt_phys) >> 3];
}

/* Record that the page-table page containing `p` was written, so the next
 * submit flushes it to memory before the GPU reads it. */
static void ppgtt_mark_page(unsigned long long *p)
{
    ULONG idx;

    if (!g_ppgtt_virt || (UBYTE *)p < (UBYTE *)g_ppgtt_virt)
        return;
    idx = (ULONG)(((UBYTE *)p - (UBYTE *)g_ppgtt_virt) >> 12);
    if (idx >= g_ppgtt_pages || idx >= PPGTT_MAX_PAGES)
        return;
    g_ppgtt_dirty_map[idx >> 5] |= 1u << (idx & 31);
}

static unsigned long long ppgtt_new_table(void)
{
    ULONG idx;
    if (g_ppgtt_next_page >= g_ppgtt_pages)
    {
        bug("[IntelHD ppgtt] EXHAUSTED: next=%u pages=%u\n",
            (unsigned)g_ppgtt_next_page, (unsigned)g_ppgtt_pages);
        return 0;
    }
    idx = g_ppgtt_next_page++;
    memset(&g_ppgtt_virt[idx * 512], 0, 4096);
    ppgtt_mark_page(&g_ppgtt_virt[idx * 512]);
    return g_ppgtt_phys + (unsigned long long)idx * 4096ULL;
}

/*
 * Map [va, va+size) to [pa, pa+size) in the context PPGTT using 4 KiB pages.
 * Mesa iris uses softpin GPU virtual addresses from fixed memory zones (0,
 * 4 GB, 8 GB, 12 GB, ...); the GPU resolves those through this PPGTT, so every
 * BO used by a batch must be mapped here before submission.
 */
void intelhd_ppgtt_map(struct IntelHDCardData *carddata, ULONG ctx_id,
    unsigned long long va, unsigned long long pa, unsigned long long size)
{
    unsigned long long v, end;

    if (!ppgtt_get(carddata, ctx_id))
        return;

    /* Record (dedup by VA) so a re-init can replay the mappings.  If the
     * mapping is already exactly what we recorded, the page tables are still
     * correct (they are preserved across re-init) and there is nothing to
     * walk: this is the common case for textures/state BOs on every submit. */
    {
        int found = ppm_find_va(va);
        if (found >= 0) {
            if (g_ppm[found].pa == pa && g_ppm[found].size == size)
                return;   /* unchanged in this context: PTEs/TLB correct */
            if (g_ppm[found].pa != pa) {
                static int _rl = 0;
                if (_rl < 40) {
                    bug("[IntelHD ppgtt] VA REMAP va=0x%llx old=0x%llx new=0x%llx size=%llu\n",
                        va, g_ppm[found].pa, pa, size);
                    _rl++;
                }
            }
            g_ppm[found].pa = pa; g_ppm[found].size = size;
        } else if (g_ppm_n < PPGTT_MAP_CACHE) {
            g_ppm[g_ppm_n].va = va; g_ppm[g_ppm_n].pa = pa;
            g_ppm[g_ppm_n].size = size;
            ppm_hash_add(va, g_ppm_n);
            g_ppm_n++;
        }
    }

    if (!g_ppgtt_virt || size == 0)
        return;

    end = (va + size + 0xfffULL) & ~0xfffULL;
    v   = va & ~0xfffULL;
    pa &= ~0xfffULL;

    for (; v < end; v += 0x1000ULL, pa += 0x1000ULL)
    {
        unsigned i4 = (v >> 39) & 0x1ff;
        unsigned i3 = (v >> 30) & 0x1ff;
        unsigned i2 = (v >> 21) & 0x1ff;
        unsigned i1 = (v >> 12) & 0x1ff;
        unsigned long long *pml4 = g_ppgtt_virt;
        unsigned long long *pdp, *pd, *pt, t;

        if (!(pml4[i4] & GEN8_PTE_PRESENT))
        {
            t = ppgtt_new_table();
            if (!t) return;
            pml4[i4] = t | GEN8_PPGTT_TBL;
            ppgtt_mark_page(pml4);
        }
        pdp = ppgtt_page_ptr(pml4[i4] & ~0xfffULL);
        if (!(pdp[i3] & GEN8_PTE_PRESENT))
        {
            t = ppgtt_new_table();
            if (!t) return;
            pdp[i3] = t | GEN8_PPGTT_TBL;
            ppgtt_mark_page(pdp);
        }
        pd = ppgtt_page_ptr(pdp[i3] & ~0xfffULL);
        if (!(pd[i2] & GEN8_PTE_PRESENT))
        {
            t = ppgtt_new_table();
            if (!t) return;
            pd[i2] = t | GEN8_PPGTT_TBL;
            ppgtt_mark_page(pd);
        }
        pt = ppgtt_page_ptr(pd[i2] & ~0xfffULL);
        {
            unsigned long long npte = (pa & ~0xfffULL) | GEN8_PTE_PRESENT |
                GEN8_PTE_RW | GEN8_PPGTT_PTE;
            if (pt[i1] != npte)
            {
                if (pt[i1])
                    g_ppgtt_dirty = 1;    /* remap: TLB invalidation needed */
                pt[i1] = npte;
                ppgtt_mark_page(pt);
                g_gtt_flush_needed = 1;   /* global GTT flush at submit */
            }
        }
    }

    /* Do NOT flush the whole 32 MB page-table BO here: this runs for every
     * exec object of every frame and used to dominate the frame time.  The
     * submit path flushes the used page-table pages once per submission. */

    /* The global GTT flush is deferred to the submit path (forcewake already
     * held) instead of poking GFX_FLSH_CNTL for every mapping - including
     * during iris context creation, which was a source of intermittent
     * hard-locks. */
    (void)carddata;
}

/* Clear all per-process translations when a new pipe screen/app starts: iris
 * softpin VAs repeat for every process, so PTEs left by the previous app can
 * resolve a new private BO to freed/reused memory.  The next submit's
 * PIPE_CONTROL TLB invalidation (g_ppgtt_dirty) covers the flush. */
void intelhd_ring_reset_ppgtt(struct IntelHDCardData *carddata)
{
    int i;

#if INTEL_ASYNC_SUBMIT
    intelhd_ring_wait_3d(carddata);
#endif
    primary_clear();

    /* New app/first screen: drop every context's private page tables so the
     * next iris context starts from a clean address space and slots can be
     * reused. */
    for (i = 0; i < PPGTT_CTX_MAX; i++)
    {
        struct ihd_ppctx *c = &g_ppctx[i];
        if (c->used && c->gem_handle)
            arosdrm_free_private(c->gem_handle);
        memset(c, 0, sizeof(*c));
    }
    g_cur_ppgtt = NULL;

    /* Drop additional LRCs: their PPGTTs are gone.  The ring/seqno/context BOs
     * are intentionally leaked (a few hundred KB) because the engine may
     * still hold a descriptor for them in an ELSP port. */
    {
        int i;
        for (i = 0; i < INTEL_LRC_MAX; i++)
            g_lrc[i].ready = FALSE;
    }

    /* Establish the default context (the LRC's ctx_id is 1, matching the
     * first iris GEM context) so macros/PDP0 always have a valid table set. */
    {
        struct ihd_ppctx *pc = ppgtt_get(carddata, 1);
        IntelHDRing *r = &g_rings[INTEL_RING_RCS];
        if (pc && r->ready && r->reg_state)
        {
            r->ppgtt_phys = pc->phys;
            r->reg_state[CTX_PDP0_UDW + 1] = (ULONG)(pc->phys >> 32);
            r->reg_state[CTX_PDP0_LDW + 1] = (ULONG)pc->phys;
            r->reg_state_dirty_all = TRUE;
            r->force_restore = TRUE;
            r->last_hw_ctx = 0xffffffffUL;
        }
        g_cur_lrc = r;
    }
}

/* Re-apply every recorded mapping (after a re-init rebuilt the PPGTT empty). */
static void ppgtt_replay(struct IntelHDCardData *carddata)
{
    int k;
    for (k = 0; k < g_ppm_n; k++)
        intelhd_ppgtt_map(carddata, g_cur_ppgtt->id,
            g_ppm[k].va, g_ppm[k].pa, g_ppm[k].size);
}

/* Walk the context PPGTT for one VA and return its PTE (0 = not present).
 * Diagnostic: compare before/after a re-init to see what mapping is lost. */
static unsigned long long ppgtt_walk(unsigned long long va)
{
    unsigned i4 = (va >> 39) & 0x1ff;
    unsigned i3 = (va >> 30) & 0x1ff;
    unsigned i2 = (va >> 21) & 0x1ff;
    unsigned i1 = (va >> 12) & 0x1ff;
    unsigned long long *pml4, *pdp, *pd, *pt;

    if (!g_ppgtt_virt)
        return 0;
    pml4 = g_ppgtt_virt;
    if (!(pml4[i4] & GEN8_PTE_PRESENT)) return 0;
    pdp = ppgtt_page_ptr(pml4[i4] & ~0xfffULL);
    if (!(pdp[i3] & GEN8_PTE_PRESENT)) return 0;
    pd = ppgtt_page_ptr(pdp[i3] & ~0xfffULL);
    if (!(pd[i2] & GEN8_PTE_PRESENT)) return 0;
    pt = ppgtt_page_ptr(pd[i2] & ~0xfffULL);
    return pt[i1];
}

static void ppgtt_dump(const char *tag)
{
    int k, present = 0, shown = 0;
    unsigned long long tot = 0;

    for (k = 0; k < g_ppm_n; k++)
    {
        unsigned long long pte = ppgtt_walk(g_ppm[k].va);
        if (pte & GEN8_PTE_PRESENT) present++;
        else tot++;
        if (shown < 8)
        {
            bug("[IntelHD ppgtt] %s va=0x%llx pte=0x%llx %s\n", tag,
                g_ppm[k].va, pte, (pte & 1) ? "OK" : "MISSING");
            shown++;
        }
    }
    bug("[IntelHD ppgtt] %s: g_ppm_n=%d present=%d missing=%llu\n",
        tag, g_ppm_n, present, tot);
}

/*
 * Bring an engine up in execlists (LRC) mode. Builds a logical ring context:
 *   page0          : unused (Linux's GuC shared page - keeps the layout identical)
 *   page1 (0x1000) : Per-Process HW Status Page <- context descriptor LRCA
 *   page2 (0x2000) : register state (LRI stream) <- ce->lrc_reg_state
 * (BDW PRM Vol 6: the context image starts with the PPHWSP, then ring context.)
 * The engine is switched to execlists and the global HWS page is programmed.
 *
 * This is the prerequisite for BLT and 3D (Mesa iris) acceleration: the legacy
 * ring executes MI commands but the engine faults on BLT/render commands.
 */
int intelhd_ring_init_execlists(struct IntelHDCardData *carddata, ULONG engine,
    ULONG ctx_id)
{
    IntelHDRing *r;
    ULONG base, i;
    ULONG *regs;
    unsigned long long desc;
    drm_intel_bo *keep_ppgtt;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = &g_rings[engine];
    if (r->ready)
    {
        if (r->execlists)
            return 0;
        intelhd_ring_fini(carddata, engine);   /* tear down a legacy bring-up */
    }
    if (!carddata || !carddata->mmio || !carddata->bufmgr)
        return -1;

    base = ring_engines[engine].mmio_base;
    /* Keep the 32 MB PPGTT page-table BO (and the live page tables) across a
     * re-init.  memset(r) below used to clobber r->ppgtt_bo, so every recovery
     * allocated a brand-new PPGTT: that rebuilt the tables from the incomplete
     * g_ppm replay cache (missing iris mappings not present in an exec list)
     * and leaked 32 MB of physical memory / GTT aperture per attempt.  The
     * missing PTEs showed up as FAULT=0xc1 (invalid PTE) on the retried batch. */
    keep_ppgtt = r->ppgtt_bo;
    memset(r, 0, sizeof(*r));
    r->ppgtt_bo = keep_ppgtt;
    r->cd = carddata;
    r->mmio_base = base;
    r->name = ring_engines[engine].name;
    r->ring_size = RING_SIZE;
    r->ctx_id = ctx_id;
    r->execlists = TRUE;

    if (ring_alloc(carddata, "ring", RING_SIZE, &r->ring_bo,
                   &r->ring_ggtt, &r->ring_virt) ||
        ring_alloc(carddata, "hws", 4096, &r->hws_bo,
                   &r->hws_ggtt, &r->hws_virt) ||
        ring_alloc(carddata, "seqno", 4096, &r->seqno_bo,
                   &r->seqno_ggtt, &r->seqno_virt) ||
        ring_alloc(carddata, "ctx", CONTEXT_BO_SIZE, &r->ctx_bo,
                   &r->ctx_ggtt, &r->ctx_virt))
    {
        bug("[IntelHD ring] %s execlists init: BO alloc/map failed\n", r->name);
        return -1;
    }

    memset(r->ring_virt, 0, RING_SIZE);
    memset(r->hws_virt, 0, 4096);
    memset(r->seqno_virt, 0, 4096);
    memset(r->ctx_virt, 0, CONTEXT_BO_SIZE);

    {
        struct ihd_ppctx *pc = ppgtt_get(carddata, ctx_id);
        if (!pc)
        {
            bug("[IntelHD ring] %s execlists init: PPGTT context alloc failed\n",
                r->name);
            return -1;
        }
        r->ppgtt_bo = NULL;          /* contexts own their private page tables */
        r->ppgtt_phys = pc->phys;
    }

    regs = (ULONG *)((UBYTE *)r->ctx_virt + LRC_STATE_PN * 4096);
    r->reg_state = regs;
    r->reg_state_dirty_all = TRUE;

    /* Header 0: ring/engine context registers (14 on RCS, 11 otherwise). */
    regs[CTX_LRI_HEADER_0] =
        MI_LOAD_REGISTER_IMM(engine == INTEL_RING_RCS ? 14 : 11) |
        MI_LRI_FORCE_POSTED;
    ctx_reg(regs, CTX_CONTEXT_CONTROL, RING_CONTEXT_CONTROL(base),
        MASKED_BIT_DISABLE(CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT) |
        MASKED_BIT_ENABLE(CTX_CTRL_INHIBIT_SYN_CTX_SWITCH));
    /* Match Linux gen8_init_reg_state(): allow SAVE and RESTORE, only
     * INHIBIT_SYN_CTX_SWITCH is set.  Inhibiting RESTORE meant the saved LRC
     * register state was never applied on a context switch. */
    regs[CTX_CONTEXT_CONTROL + 1] |= MASKED_BIT_DISABLE(
        CTX_CTRL_ENGINE_CTX_SAVE_INHIBIT | CTX_CTRL_RS_CTX_ENABLE);
    ctx_reg(regs, CTX_RING_HEAD, RING_HEAD(base), 0);
    ctx_reg(regs, CTX_RING_TAIL, RING_TAIL(base), 0);
    ctx_reg(regs, CTX_RING_BUFFER_START, RING_START(base), r->ring_ggtt);
    ctx_reg(regs, CTX_RING_BUFFER_CONTROL, RING_CTL(base),
        RING_CTL_SIZE(RING_SIZE) | RING_VALID);
    ctx_reg(regs, CTX_BB_HEAD_U, RING_BBADDR_UDW(base), 0);
    ctx_reg(regs, CTX_BB_HEAD_L, RING_BBADDR(base), 0);
    ctx_reg(regs, CTX_BB_STATE, RING_BBSTATE(base), RING_BB_PPGTT);
    ctx_reg(regs, CTX_SECOND_BB_HEAD_U, RING_SBBADDR_UDW(base), 0);
    ctx_reg(regs, CTX_SECOND_BB_HEAD_L, RING_SBBADDR(base), 0);
    ctx_reg(regs, CTX_SECOND_BB_STATE, RING_SBBSTATE(base), 0);
    if (engine == INTEL_RING_RCS)
    {
        ctx_reg(regs, CTX_RCS_INDIRECT_CTX, RING_INDIRECT_CTX(base), 0);
        ctx_reg(regs, CTX_RCS_INDIRECT_CTX_OFFSET,
            RING_INDIRECT_CTX_OFFSET(base), 0);
        ctx_reg(regs, CTX_BB_PER_CTX_PTR, RING_BB_PER_CTX_PTR(base), 0);
    }

    /* Header 1: timestamp + page directory pointers (GGTT-only: all zero). */
    regs[CTX_LRI_HEADER_1] = MI_LOAD_REGISTER_IMM(9) | MI_LRI_FORCE_POSTED;
    ctx_reg(regs, CTX_CTX_TIMESTAMP, RING_CTX_TIMESTAMP(base), 0);
    ctx_reg(regs, CTX_PDP3_UDW, GEN8_RING_PDP_UDW(base, 3), 0);
    ctx_reg(regs, CTX_PDP3_LDW, GEN8_RING_PDP_LDW(base, 3), 0);
    ctx_reg(regs, CTX_PDP2_UDW, GEN8_RING_PDP_UDW(base, 2), 0);
    ctx_reg(regs, CTX_PDP2_LDW, GEN8_RING_PDP_LDW(base, 2), 0);
    ctx_reg(regs, CTX_PDP1_UDW, GEN8_RING_PDP_UDW(base, 1), 0);
    ctx_reg(regs, CTX_PDP1_LDW, GEN8_RING_PDP_LDW(base, 1), 0);
    /* 4-level PPGTT: PDP0 holds the PML4 physical address (PDP1-3 unused). */
    ctx_reg(regs, CTX_PDP0_UDW, GEN8_RING_PDP_UDW(base, 0),
        (ULONG)(r->ppgtt_phys >> 32));
    ctx_reg(regs, CTX_PDP0_LDW, GEN8_RING_PDP_LDW(base, 0),
        (ULONG)r->ppgtt_phys);

    /* Header 2: R_PWR_CLK_STATE (RCS only). */
    if (engine == INTEL_RING_RCS)
    {
        regs[CTX_LRI_HEADER_2] = MI_LOAD_REGISTER_IMM(1);
        ctx_reg(regs, CTX_R_PWR_CLK_STATE, GEN8_R_PWR_CLK_STATE, 0);
    }

    regs[CTX_END] = MI_BATCH_BUFFER_END;
    if (carddata->Generation >= 100)
        regs[CTX_END] |= 1;   /* BIT(0) on Gen10+ (Linux intel_lrc.c) */

    /* Context descriptor (Linux lrc_descriptor, Gen8/9). 4-level PPGTT ->
     * INTEL_LEGACY_64B_CONTEXT (matches Linux's ppgtt-type on SKL/KBL). */
    desc = (unsigned long long)INTEL_LEGACY_64B_CONTEXT
        << GEN8_CTX_ADDRESSING_MODE_SHIFT;
    desc |= GEN8_CTX_VALID | GEN8_CTX_PRIVILEGE;
    if (carddata->Generation >= 80 && carddata->Generation < 90)
        desc |= GEN8_CTX_L3LLC_COHERENT;   /* Gen8 only */
    if (INTEL_CTX_FORCE_RESTORE)
        desc |= CTX_DESC_FORCE_RESTORE;    /* force a full context reload */
    desc |= (unsigned long long)r->ctx_ggtt + LRC_HEADER_PAGES * 4096;
    desc |= (unsigned long long)ctx_id << 32;
    r->lrc_desc = desc;

    g_rcs_hung = 0;

    ring_forcewake_get(carddata);

    /* Clear any stale (sticky) fault left by a previous crashed submission. */
    ring_write(carddata, GEN8_RING_FAULT_REG, 0);

    /* Mask GT interrupts on all GT blocks: we have no GT IRQ handler, and an
     * unserviced fault interrupt floods the CPU and hard-locks the system. */
    { int gt; for (gt = 0; gt < 4; gt++) {
        ring_write(carddata, GEN8_GT_IER(gt), 0);
        ring_write(carddata, GEN8_GT_IIR(gt), 0xffffffff);
        ring_write(carddata, GEN8_GT_IMR(gt), 0xffffffff);
    } }

    /* Mask PCU/power-management interrupts too: no handler exists for them
     * and an unserviced PM event can flood the CPU. */
    ring_write(carddata, 0x4402c, 0);          /* GEN6_PMIER  */
    ring_write(carddata, 0x44028, 0xffffffff); /* GEN6_PMIIR  */
    ring_write(carddata, 0x44024, 0xffffffff); /* GEN6_PMIMR  */

    /* Global HW status page + CSB pointers (entry stride = 2 dwords; Linux
     * invalidates every dword of the 6 entries, then sets the write pointer). */
    ring_write(carddata, RING_HWS_PGA(base), r->hws_ggtt);
    ring_write(carddata, RING_HWSTAM(base), ~0u);
    for (i = 0; i < GEN8_CSB_ENTRIES * 2; i++)
        r->hws_virt[I915_HWS_CSB_BUF0_INDEX + i] = 0xffffffff;
    r->hws_virt[I915_HWS_CSB_WRITE_INDEX] = GEN8_CSB_ENTRIES - 1;
    g_csb_head[engine] = GEN8_CSB_ENTRIES - 1;
    /* Match the hardware read pointer to the programmed write pointer so the
     * first event lands in CSB[0]. */
    ring_write(carddata, RING_CONTEXT_STATUS_PTR(base),
        ((ULONG)GEN8_CSB_READ_PTR_MASK << 16) |
        (((ULONG)(GEN8_CSB_ENTRIES - 1) & GEN8_CSB_PTR_MASK)
            << GEN8_CSB_READ_PTR_SHIFT));

    /* Enable execlists (Linux enable_execlists). */
    ring_write(carddata, RING_MODE_GEN7(base),
        MASKED_BIT_ENABLE(GFX_RUN_LIST_ENABLE));
    ring_write(carddata, RING_MI_MODE(base), MASKED_BIT_DISABLE(STOP_RING));
    (void)ring_read(carddata, RING_HWS_PGA(base));   /* posting read */

    r->tail = 0;
    r->seqno = 0;
    r->ready = TRUE;
    g_cur_lrc = r;

    bug("[IntelHD ring] %s execlists init: ring=0x%08lx ctx=0x%08lx hws=0x%08lx "
        "ctx_id=%lu ppgtt=0x%08lx%08lx CTL=0x%08lx MI_MODE=0x%08lx "
        "MODE=0x%08lx desc=0x%08lx%08lx\n",
        r->name, r->ring_ggtt, r->ctx_ggtt, r->hws_ggtt, ctx_id,
        (ULONG)(r->ppgtt_phys >> 32), (ULONG)r->ppgtt_phys,
        ring_read(carddata, RING_CTL(base)),
        ring_read(carddata, RING_MI_MODE(base)),
        ring_read(carddata, RING_MODE_GEN7(base)),
        (ULONG)(desc >> 32), (ULONG)desc);

    ring_forcewake_put(carddata);
    return 0;
}

/*
 * Build an additional logical render context (one iris hw_ctx_id).  It shares
 * the engine-global HWS/CSB page with the default context but owns its ring,
 * seqno BO, context image and PDP0 (per-context PPGTT).
 */
static int ring_lrc_build(struct IntelHDCardData *carddata, IntelHDRing *r,
    ULONG hw_ctx_id, unsigned long long ppgtt_phys)
{
    ULONG base = ring_engines[INTEL_RING_RCS].mmio_base;
    ULONG *regs;
    unsigned long long desc;

    memset(r, 0, sizeof(*r));
    r->cd = carddata;
    r->mmio_base = base;
    r->name = ring_engines[INTEL_RING_RCS].name;
    r->ring_size = RING_SIZE;
    r->ctx_id = hw_ctx_id;
    r->execlists = TRUE;
    /* A newly built LRC must be fully loaded on its first submission.  Without
     * this the engine can lite-restore the previous context and never apply
     * this LRC's PDP0/ring state -> RCS timeout/hang on the second window's
     * first batch. */
    r->force_restore = TRUE;
    r->ppgtt_phys = ppgtt_phys;
    /* Share the engine-global HWS/CSB page (RING_HWS_PGA is per engine). */
    r->hws_bo = g_rings[INTEL_RING_RCS].hws_bo;
    r->hws_ggtt = g_rings[INTEL_RING_RCS].hws_ggtt;
    r->hws_virt = g_rings[INTEL_RING_RCS].hws_virt;

    if (ring_alloc(carddata, "ring", RING_SIZE, &r->ring_bo,
                   &r->ring_ggtt, &r->ring_virt) ||
        ring_alloc(carddata, "seqno", 4096, &r->seqno_bo,
                   &r->seqno_ggtt, &r->seqno_virt) ||
        ring_alloc(carddata, "ctx", CONTEXT_BO_SIZE, &r->ctx_bo,
                   &r->ctx_ggtt, &r->ctx_virt))
    {
        bug("[IntelHD ring] LRC %lu: BO alloc/map failed\n", (unsigned long)hw_ctx_id);
        return -1;
    }

    memset(r->ring_virt, 0, RING_SIZE);
    memset(r->seqno_virt, 0, 4096);
    memset(r->ctx_virt, 0, CONTEXT_BO_SIZE);

    regs = (ULONG *)((UBYTE *)r->ctx_virt + LRC_STATE_PN * 4096);
    r->reg_state = regs;
    r->reg_state_dirty_all = TRUE;

    regs[CTX_LRI_HEADER_0] = MI_LOAD_REGISTER_IMM(14) | MI_LRI_FORCE_POSTED;
    ctx_reg(regs, CTX_CONTEXT_CONTROL, RING_CONTEXT_CONTROL(base),
        MASKED_BIT_DISABLE(CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT) |
        MASKED_BIT_ENABLE(CTX_CTRL_INHIBIT_SYN_CTX_SWITCH));
    regs[CTX_CONTEXT_CONTROL + 1] |= MASKED_BIT_DISABLE(
        CTX_CTRL_ENGINE_CTX_SAVE_INHIBIT | CTX_CTRL_RS_CTX_ENABLE);
    ctx_reg(regs, CTX_RING_HEAD, RING_HEAD(base), 0);
    ctx_reg(regs, CTX_RING_TAIL, RING_TAIL(base), 0);
    ctx_reg(regs, CTX_RING_BUFFER_START, RING_START(base), r->ring_ggtt);
    ctx_reg(regs, CTX_RING_BUFFER_CONTROL, RING_CTL(base),
        RING_CTL_SIZE(RING_SIZE) | RING_VALID);
    ctx_reg(regs, CTX_BB_HEAD_U, RING_BBADDR_UDW(base), 0);
    ctx_reg(regs, CTX_BB_HEAD_L, RING_BBADDR(base), 0);
    ctx_reg(regs, CTX_BB_STATE, RING_BBSTATE(base), RING_BB_PPGTT);
    ctx_reg(regs, CTX_SECOND_BB_HEAD_U, RING_SBBADDR_UDW(base), 0);
    ctx_reg(regs, CTX_SECOND_BB_HEAD_L, RING_SBBADDR(base), 0);
    ctx_reg(regs, CTX_SECOND_BB_STATE, RING_SBBSTATE(base), 0);
    ctx_reg(regs, CTX_RCS_INDIRECT_CTX, RING_INDIRECT_CTX(base), 0);
    ctx_reg(regs, CTX_RCS_INDIRECT_CTX_OFFSET,
        RING_INDIRECT_CTX_OFFSET(base), 0);
    ctx_reg(regs, CTX_BB_PER_CTX_PTR, RING_BB_PER_CTX_PTR(base), 0);

    regs[CTX_LRI_HEADER_1] = MI_LOAD_REGISTER_IMM(9) | MI_LRI_FORCE_POSTED;
    ctx_reg(regs, CTX_CTX_TIMESTAMP, RING_CTX_TIMESTAMP(base), 0);
    ctx_reg(regs, CTX_PDP3_UDW, GEN8_RING_PDP_UDW(base, 3), 0);
    ctx_reg(regs, CTX_PDP3_LDW, GEN8_RING_PDP_LDW(base, 3), 0);
    ctx_reg(regs, CTX_PDP2_UDW, GEN8_RING_PDP_UDW(base, 2), 0);
    ctx_reg(regs, CTX_PDP2_LDW, GEN8_RING_PDP_LDW(base, 2), 0);
    ctx_reg(regs, CTX_PDP1_UDW, GEN8_RING_PDP_UDW(base, 1), 0);
    ctx_reg(regs, CTX_PDP1_LDW, GEN8_RING_PDP_LDW(base, 1), 0);
    ctx_reg(regs, CTX_PDP0_UDW, GEN8_RING_PDP_UDW(base, 0),
        (ULONG)(ppgtt_phys >> 32));
    ctx_reg(regs, CTX_PDP0_LDW, GEN8_RING_PDP_LDW(base, 0),
        (ULONG)ppgtt_phys);

    regs[CTX_LRI_HEADER_2] = MI_LOAD_REGISTER_IMM(1);
    ctx_reg(regs, CTX_R_PWR_CLK_STATE, GEN8_R_PWR_CLK_STATE, 0);

    regs[CTX_END] = MI_BATCH_BUFFER_END;
    if (carddata->Generation >= 100)
        regs[CTX_END] |= 1;

    desc = (unsigned long long)INTEL_LEGACY_64B_CONTEXT
        << GEN8_CTX_ADDRESSING_MODE_SHIFT;
    desc |= GEN8_CTX_VALID | GEN8_CTX_PRIVILEGE;
    if (carddata->Generation >= 80 && carddata->Generation < 90)
        desc |= GEN8_CTX_L3LLC_COHERENT;
    desc |= (unsigned long long)r->ctx_ggtt + LRC_HEADER_PAGES * 4096;
    desc |= (unsigned long long)hw_ctx_id << 32;
    r->lrc_desc = desc;

    r->tail = 0;
    r->seqno = 0;
    r->ready = TRUE;

    bug("[IntelHD ring] LRC %lu built: ring=0x%08lx ctx=0x%08lx ppgtt=0x%llx desc=0x%016llx\n",
        (unsigned long)hw_ctx_id, r->ring_ggtt, r->ctx_ggtt,
        ppgtt_phys, desc);
    return 0;
}

/* Select (or build) the LRC for an iris hw_ctx_id. */
static IntelHDRing *lrc_get(struct IntelHDCardData *carddata, ULONG hw_ctx_id)
{
    IntelHDRing *def = &g_rings[INTEL_RING_RCS];
    int i, free_slot = -1;

    if (!hw_ctx_id)
        hw_ctx_id = def->ctx_id ? def->ctx_id : 1;

    if (def->ready && def->ctx_id == hw_ctx_id)
    {
        g_cur_lrc = def;
        (void)ppgtt_get(carddata, hw_ctx_id);
        return def;
    }

    for (i = 0; i < INTEL_LRC_MAX; i++)
    {
        if (g_lrc[i].ready && g_lrc[i].ctx_id == hw_ctx_id)
        {
            g_cur_lrc = &g_lrc[i];
            (void)ppgtt_get(carddata, hw_ctx_id);
            return g_cur_lrc;
        }
        if (!g_lrc[i].ready && free_slot < 0)
            free_slot = i;
    }

    /* First/only window (and any context first seen then) keeps using the
     * default LRC forever.  Only contexts created while a second window is
     * already open get a private LRC/PPGTT. */
    if (primary_has(hw_ctx_id) || (g_pipe_screens <= 1 && !lrc_is_extra(hw_ctx_id)))
    {
        if (g_pipe_screens <= 1)
            primary_add(hw_ctx_id);
        g_cur_lrc = def;
        (void)ppgtt_get(carddata, 1);
        return def;
    }

    if (free_slot < 0)
    {
        bug("[IntelHD ring] LRC table full (hw_ctx=%lu)\n", (unsigned long)hw_ctx_id);
        return NULL;
    }

    {
        struct ihd_ppctx *pc = ppgtt_get(carddata, hw_ctx_id);
        if (!pc)
            return NULL;
        if (ring_lrc_build(carddata, &g_lrc[free_slot], hw_ctx_id, pc->phys))
            return NULL;
        g_cur_lrc = &g_lrc[free_slot];
    }

    /* Keep engine-global fields current (they may change on recovery). */
    g_cur_lrc->cd = carddata;
    g_cur_lrc->mmio_base = ring_engines[INTEL_RING_RCS].mmio_base;
    g_cur_lrc->name = ring_engines[INTEL_RING_RCS].name;
    g_cur_lrc->ring_size = RING_SIZE;
    g_cur_lrc->execlists = TRUE;
    g_cur_lrc->hws_bo = def->hws_bo;
    g_cur_lrc->hws_ggtt = def->hws_ggtt;
    g_cur_lrc->hws_virt = def->hws_virt;
    return g_cur_lrc;
}

/*
 * Submit the current context by writing its descriptor to ELSP. The caller has
 * already loaded the context ring and updated reg_state[CTX_RING_TAIL + 1].
 * Returns immediately; the caller polls for completion. RAISES FORCEWAKE and
 * leaves it held (the engine may need the GT powered while it fetches the
 * context) - the caller must ring_forcewake_put() when done.
 */
/*
 * Rotate to a fresh logical context: allocate a new context image (LRCA), copy
 * the register state into it, build a new descriptor with a new context id and
 * point the ring at it. The engine's per-context state saturates after ~160
 * submissions (it stops latching ELSP), so rotating before then keeps the ring
 * usable. The previous context image is kept referenced (never freed) because
 * the engine may still hold it in an ELSP port.
 */
/* Keep the context resident: re-submitting the SAME LRCA makes the engine
 * re-sample the tail pointer with NO context switch (SKL Vol 2c, ELSP). Rotating
 * to a new LRCA (a different descriptor) causes a real context switch, so keep
 * rotation off by default. */
#ifndef INTEL_CTX_ROTATE
/* morph3d-only experiment: keep the same LRCA for the whole run.  The earlier
 * "~160 submission saturation" was measured with the broken wrap path (head
 * rewind + false timeouts); with the wrap fixed, lite-restore may be enough.
 * Set >0 to re-enable periodic context rotation. */
#define INTEL_CTX_ROTATE 0
#endif

static int ring_rotate_context(struct IntelHDCardData *carddata, ULONG engine)
{
    IntelHDRing *r = &g_rings[engine];
    drm_intel_bo *nbo = NULL;
    ULONG *nvirt = NULL, nggtt = 0;
    unsigned long long desc;

    if (ring_alloc(carddata, "ctx", CONTEXT_BO_SIZE, &nbo, &nggtt, &nvirt))
        return -1;
    memcpy(nvirt, r->ctx_virt, CONTEXT_BO_SIZE);

    if (r->ctx_bo)
        drm_intel_bo_reference(r->ctx_bo);   /* keep the old image alive */

    r->ctx_bo = nbo;
    r->ctx_virt = nvirt;
    r->ctx_ggtt = nggtt;
    r->reg_state = (ULONG *)((UBYTE *)nvirt + LRC_STATE_PN * 4096);
    r->ctx_id++;

    desc = (unsigned long long)INTEL_LEGACY_64B_CONTEXT
        << GEN8_CTX_ADDRESSING_MODE_SHIFT;
    desc |= GEN8_CTX_VALID | GEN8_CTX_PRIVILEGE;
    if (carddata->Generation >= 80 && carddata->Generation < 90)
        desc |= GEN8_CTX_L3LLC_COHERENT;
    if (INTEL_CTX_FORCE_RESTORE)
        desc |= CTX_DESC_FORCE_RESTORE;
    desc |= (unsigned long long)nggtt + LRC_HEADER_PAGES * 4096;
    desc |= (unsigned long long)r->ctx_id << 32;
    r->lrc_desc = desc;
    r->force_restore = TRUE;

    ring_flush_range(nvirt, CONTEXT_BO_SIZE);
    r->reg_state_dirty_all = FALSE;
    bug("[IntelHD ring] %s ctx rotate: ctx_id=%lu ggtt=0x%lx desc=0x%016llx\n",
        r->name, (unsigned long)r->ctx_id, (unsigned long)nggtt,
        (unsigned long long)desc);
    return 0;
}

/*
 * Per-engine soft reset (KBL Vol 2c): write RESET_CTL.Request Reset with the
 * 31:16 write-enable mask, poll Ready for Reset, then trigger GDRST for the
 * render domain. Recovers an engine that has stopped accepting ELSP.
 */
static void ring_engine_reset(struct IntelHDCardData *carddata, ULONG engine)
{
    IntelHDRing *r = &g_rings[engine];
    ULONG base = r->mmio_base, i;
    ULONG rctl = 0, gdrst = 0;

    if (engine != INTEL_RING_RCS)
        return;   /* only the render engine uses execlists here */

    ring_forcewake_get(carddata);
    ring_write(carddata, RING_RESET_CTL(base),
        RESET_CTL_MASK | RESET_CTL_REQUEST_RESET);
    for (i = 0; i < 2000000; i++) {
        rctl = ring_read(carddata, RING_RESET_CTL(base));
        if (rctl & RESET_CTL_READY_FOR_RESET)
            break;
    }
    ring_write(carddata, GEN6_GDRST, GEN6_GRDOM_RENDER);
    for (i = 0; i < 2000000; i++) {
        gdrst = ring_read(carddata, GEN6_GDRST);
        if (!(gdrst & GEN6_GRDOM_RENDER))
            break;
    }
    /* Linux gen8_engine_reset_cancel(): clear the reset request again.  If
     * REQUEST_RESET is left set the engine can stay in the reset-requested
     * state and refuse to latch the rebuilt context (the post-recovery
     * FAULT=0xc1/HEAD=0x724 cascade). */
    ring_write(carddata, RING_RESET_CTL(base), RESET_CTL_MASK);
    /* FAULT_REG is sticky: it only updates after SW clears the valid bit.
     * Clear it so the next timeout dump shows a fresh fault (if any). */
    ring_write(carddata, GEN8_RING_FAULT_REG, 0);
    rctl = ring_read(carddata, RING_RESET_CTL(base));
    gdrst = ring_read(carddata, GEN6_GDRST);
    ring_forcewake_put(carddata);
    bug("[IntelHD ring] %s: engine reset RSTCTL=0x%08lx GDRST=0x%08lx\n",
        r->name, rctl, gdrst);
}

static void ring_process_csb(IntelHDRing *r, ULONG engine)
{
    ULONG head, tail, guard = 0;
    if (!r->hws_virt)
        return;
    head = g_csb_head[engine];
    tail = r->hws_virt[I915_HWS_CSB_WRITE_INDEX];
    if (head == tail)
        return;
    while (head != tail && guard++ < GEN8_CSB_ENTRIES) {
        head = (head + 1) % GEN8_CSB_ENTRIES;
        (void)r->hws_virt[I915_HWS_CSB_BUF0_INDEX + 2 * head];  /* status */
    }
    g_csb_head[engine] = head;

    /* Acknowledge the consumed entries by advancing the hardware CSB read
     * pointer (bits [10:8], masked write; PRM/Linux intel_lrc irq handler).
     * Without this the CSB fills after a few context switches and the engine
     * stops switching contexts (the ~100-submission stalls after rotations). */
    ring_write(r->cd, RING_CONTEXT_STATUS_PTR(r->mmio_base),
        ((ULONG)GEN8_CSB_READ_PTR_MASK << 16) |
        (((ULONG)head & GEN8_CSB_PTR_MASK) << GEN8_CSB_READ_PTR_SHIFT));
}

int intelhd_ring_submit_execlists(struct IntelHDCardData *carddata, ULONG engine)
{
    IntelHDRing *r;
    ULONG base;
    unsigned long long desc;

    if (engine >= INTEL_RING_COUNT)
        return -1;
    r = ring_active(engine);
    if (!r->ready || !r->execlists)
        return -1;
    ring_process_csb(r, engine);   /* drain context-switch events */
    base = r->mmio_base;
    desc = r->lrc_desc;
    if (r->force_restore)
        desc |= CTX_DESC_FORCE_RESTORE;   /* ring wrapped: reload, don't lite-restore */

    /* Make the CPU's ring writes visible to the GPU.  Flush only the bytes
     * this submit wrote (the batch plus, on wrap, the NOOP filler up to the
     * end of the ring) instead of the whole 256 KB ring. */
    if (r->flush_wrap)
    {
        ULONG ring_end = RING_CTL_SIZE(r->ring_size);
        if (r->flush_start < ring_end)
            ring_flush_range((UBYTE *)r->ring_virt + r->flush_start,
                             ring_end - r->flush_start);
        if (r->flush_end)
            ring_flush_range(r->ring_virt, r->flush_end);
    }
    else if (r->flush_end > r->flush_start)
    {
        ring_flush_range((UBYTE *)r->ring_virt + r->flush_start,
                         r->flush_end - r->flush_start);
    }
    if (r->reg_state_dirty_all)
    {
        ring_flush_range(r->reg_state, LRC_RCS_STATE_SIZE);
        r->reg_state_dirty_all = FALSE;
    }
    else
    {
        /* Only CTX_RING_HEAD/TAIL changed since the last submit; both live in
         * the first 64-byte line of the LRC register state. */
        ring_flush_range(r->reg_state, 64);
    }

    /* Flush only the PPGTT page-table pages changed since the previous
     * submit.  New tables are bump-allocated, so this is normally a single
     * page; flushing [0, g_ppgtt_next_page) every submit grew O(pages) and
     * approached the whole 32 MB BO, dominating frame time. */
    if (g_cur_ppgtt && g_ppgtt_phys)
    {
        ULONG w;
        BOOL any = FALSE;

        for (w = 0; w < PPGTT_MAX_PAGES / 32; w++)
        {
            ULONG bits = g_ppgtt_dirty_map[w];

            if (!bits)
                continue;
            g_ppgtt_dirty_map[w] = 0;
            any = TRUE;
            while (bits)
            {
                ULONG b = (ULONG)__builtin_ctz(bits);
                ULONG idx = w * 32 + b;

                bits &= bits - 1;
                if (idx < g_ppgtt_pages)
                    ring_clflush_range((UBYTE *)g_ppgtt_virt + idx * 4096,
                                       4096);
            }
        }
        if (any)
            __asm__ __volatile__("mfence" ::: "memory");
    }

    ring_forcewake_get(carddata);
    if (g_gtt_flush_needed)
    {
        arosdrm_gtt_invalidate();
        g_gtt_flush_needed = 0;
    }
    /*
     * Only the ELSP submission is written per submit. Historically this
     * function also re-wrote RING_MODE_GEN7 / RING_MI_MODE (STOP_RING) /
     * RING_HWS_PGA every time; those are init-only in Linux (enable_execlists)
     * and re-toggling STOP_RING / the run-list each submit forces the engine to
     * idle and switch the context out - 160 full context switches and the
     * engine then refuses ELSP. Leaving them alone lets the context stay
     * resident between submissions (lite-restore), like Linux.
     */
#if !INTEL_ELSP_SINGLE_PORT
    ring_write(carddata, RING_ELSP(base), 0);
    ring_write(carddata, RING_ELSP(base), 0);
#endif
    ring_write(carddata, RING_ELSP(base), (ULONG)(desc >> 32));
    ring_write(carddata, RING_ELSP(base), (ULONG)desc);
    (void)ring_read(carddata, RING_EXECLIST_STATUS_LO(base)); /* posting read */
    return 0;
}

/*
 * Emit 12 dwords that invalidate the PPGTT TLB:
 *   - a NULL PIPE_CONTROL (Gen9 Wa before VF cache invalidate),
 *   - a PIPE_CONTROL with TLB_INVALIDATE + the state/VF/texture cache
 *     invalidates and a GGTT post-sync write to our seqno page.
 * This is the Linux gen8_emit_flush_render() invalidation sequence.  Gen8/9
 * do not honour GFX_FLSH_CNTL_GEN6 for per-process (PPGTT) translations.
 */
static ULONG *emit_ppgtt_tlb_flush(ULONG *p, ULONG scratch_ggtt)
{
    *p++ = GFX_OP_PIPE_CONTROL(6);
    *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0;
    *p++ = GFX_OP_PIPE_CONTROL(6);
    *p++ = PIPE_CONTROL_CS_STALL |
           PIPE_CONTROL_TLB_INVALIDATE |
           PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE |
           PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
           PIPE_CONTROL_VF_CACHE_INVALIDATE |
           PIPE_CONTROL_CONST_CACHE_INVALIDATE |
           PIPE_CONTROL_STATE_CACHE_INVALIDATE |
           PIPE_CONTROL_QW_WRITE |
           PIPE_CONTROL_GLOBAL_GTT_IVB;
    *p++ = scratch_ggtt;
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    return p;
}

/*
 * Completion tail appended after the batch body (11 dwords):
 *   PIPE_CONTROL(render-target flush | CS stall)
 *   MI_STORE_DWORD_IMM (GGTT) -> seqno page
 *   MI_BATCH_BUFFER_END
 * The breadcrumb is only written after the render-target flush has completed,
 * so a landed breadcrumb means the CPU cache flush + present can safely read
 * the surface.  Polling RING_HEAD is NOT sufficient: HEAD reaches the end when
 * the stream is fetched, while a CS-stall pipe control may still be waiting.
 */
static ULONG *emit_submit_tail(ULONG *p, ULONG seqno_ggtt, ULONG seq)
{
    *p++ = GFX_OP_PIPE_CONTROL(6);
    *p++ = PIPE_CONTROL_RENDER_TARGET_FLUSH | PIPE_CONTROL_CS_STALL;
    *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0;
    *p++ = MI_STORE_DWORD_IMM_GEN4 | MI_USE_GGTT;
    *p++ = seqno_ggtt;
    *p++ = 0;
    *p++ = seq;
    *p++ = MI_BATCH_BUFFER_END;
    return p;
}

/*
 * Reusable execlists submit: copy the batch into the persistent context ring,
 * replace its END with a flush + breadcrumb + END, arm the context
 * (CTX_RING_HEAD/TAIL), re-write ELSP (both ports), and wait for the breadcrumb.
 * The ring is circular; if the batch does not fit at the tail we fill the rest
 * with NOOPs and wrap naturally (never rewinding HEAD).
 */
/* Diagnostic: submit only the first N dwords of a batch (must be a command
 * boundary).  Used to bisect a batch that wedges the engine. 0 = full batch. */
#ifndef INTEL_BATCH_TRUNC
#define INTEL_BATCH_TRUNC 0     /* 0 = submit the full batch */
#endif

static int intelhd_ring_execlists_submit_dwords(struct IntelHDCardData *carddata,
    ULONG engine, const ULONG *src, ULONG dw, int retry)
{
    if (g_rcs_hung)
        return 0;
    IntelHDRing *r = ring_active(engine);
    ULONG i, start, end, seq, head, prev_tail;
    ULONG pc_dw, body, total, pad;
    volatile ULONG *sq;
    BOOL wrap = FALSE;
    int rc;

#if INTEL_BATCH_TRUNC > 0
    if (dw > INTEL_BATCH_TRUNC)
    {
        static int _tl = 0;
        if (_tl < 8) {
            bug("[IntelHD ring] %s TRUNC batch %lu -> %d dwords\n",
                r->name, (unsigned long)dw, INTEL_BATCH_TRUNC);
            _tl++;
        }
        dw = INTEL_BATCH_TRUNC;
    }
#endif

    body = find_batch_end(src, dw);
    /* TLB/state invalidation is only required when *this* context changed its
     * PPGTT mappings (g_ppgtt_dirty is per-context and is set on remaps / a
     * fresh address space).  Per-context PPGTT already isolates the aliased
     * fixed-address BOs (binder/border-colour pool) between windows, so the old
     * unconditional g_pipe_screens > 1 flush was wasted work on every submit.
     * INTEL_FORCE_MW_PC=1 restores it as a diagnostic fallback. */
    pc_dw = (g_ppgtt_dirty || (INTEL_FORCE_MW_PC && g_pipe_screens > 1)) ? 12 : 0;
    pad = ((pc_dw + body + 11) & 1) ? 1 : 0;   /* 8-byte aligned tail */
    total = pc_dw + body + pad + 11;

#if INTEL_CTX_ROTATE > 0
    /* Rotate to a fresh context before the engine's per-context state
     * saturates. */
    if (++r->submit_count > INTEL_CTX_ROTATE) {
        r->submit_count = 0;
        ring_rotate_context(carddata, engine);
    }
#else
    r->submit_count++;
#endif

    head = r->head;
    prev_tail = r->tail;
    if (r->tail + total * 4 + 8 > RING_CTL_SIZE(r->ring_size))
    {
        /* The batch does not fit at the current tail.  Do NOT rewind the
         * context HEAD to 0: the engine treats a rewound HEAD as "ring empty"
         * and silently drops the submission (HEAD/TAIL then sit at the old
         * end forever, which is the wrap-time stall).  Instead fill the rest
         * of the ring with NOOPs, write the batch at offset 0, and let the
         * engine run through the filler and wrap naturally to the new tail. */
        ULONG ring_end = RING_CTL_SIZE(r->ring_size);
        ULONG *p;
#if INTEL_ASYNC_TEST || INTEL_ASYNC_SUBMIT
        /* Batched/async submission: the engine may still be reading the ring.
         * Before overwriting it, wait until it has consumed everything up to
         * the current head (= last submitted end). */
        if (INTEL_ASYNC_TEST || g_ring_async)
        {
            ULONG hd = 0;
            for (i = 0; i < 4000000; i++) {
                hd = ring_read(carddata, RING_HEAD(r->mmio_base)) &
                     RING_HEAD_OFFSET_MASK;
                if (hd == (r->head & RING_HEAD_OFFSET_MASK))
                    break;
            }
        }
#endif
        p = (ULONG *)((UBYTE *)r->ring_virt + r->tail);
        while ((ULONG)((UBYTE *)p - (UBYTE *)r->ring_virt) < ring_end)
            *p++ = MI_NOOP;
        r->tail = 0;
        wrap = TRUE;
        { extern int iris_aros_frame; static int _wl = 0;
          if (_wl < 200) {
              bug("[IntelHD ring] %s WRAP frame=%d submit=%u\n",
                  r->name, iris_aros_frame, (unsigned)r->submit_count);
              _wl++;
          } }
    }

    start = r->tail;
    {
        ULONG *p = (ULONG *)((UBYTE *)r->ring_virt + start);
        if (pc_dw)
            p = emit_ppgtt_tlb_flush(p, r->seqno_ggtt);
        for (i = 0; i < body; i++)
            *p++ = src[i];
        for (i = 0; i < pad; i++)
            *p++ = MI_NOOP;
        seq = ++r->seqno;
        p = emit_submit_tail(p, r->seqno_ggtt, seq);
        end = start + total * 4;
        /* The invalidation is now part of this batch. */
        if (pc_dw)
            g_ppgtt_dirty = 0;
    }

    r->tail = end;
    r->head = end;
    /* Record exactly which ring bytes this submit wrote so
     * intelhd_ring_submit_execlists() flushes only those. On wrap the NOOP
     * filler [prev_tail, ring_end) and the batch [0, end) were both written. */
    if (wrap)
    {
        r->flush_start = prev_tail;
        r->flush_wrap = TRUE;
    }
    else
    {
        r->flush_start = start;
        r->flush_wrap = FALSE;
    }
    r->flush_end = end;
    /* Wrapping no longer rewinds HEAD, so it must not force a context reload:
     * the engine continues from its current HEAD through the NOOP filler and
     * across the ring boundary to the new tail. */
    r->force_restore = INTEL_CTX_FORCE_RESTORE || r->force_restore;
    { extern int iris_aros_frame; static int _sl = 0;
      if ((wrap || r->submit_count < 40 || (r->submit_count & 31) == 0) && _sl < 400) {
          bug("[IntelHD ring] %s pos start=%lu end=%lu wrap=%d submit=%u frame=%d\n",
              r->name, (unsigned long)start, (unsigned long)end, (int)wrap,
              (unsigned)r->submit_count, iris_aros_frame);
          _sl++;
      } }
    r->seqno_virt[0] = 0;
    arosdrm_clflush((void *)r->seqno_virt);
    __asm__ __volatile__("mfence" ::: "memory");

    /* Arm the context with this batch's range. */
    r->reg_state[CTX_RING_HEAD + 1] = head;
    r->reg_state[CTX_RING_TAIL + 1] = end;
    __asm__ __volatile__("mfence" ::: "memory");

    /* Remember the batch in RAM before submission: if the GPU hangs we dump
     * it without touching MMIO. */
    if (!g_rcs_hung) {
        ULONG ncopy = dw < HUNG_BATCH_DWORDS ? dw : HUNG_BATCH_DWORDS;
        memcpy(g_hung_batch, src, ncopy * sizeof(ULONG));
        g_hung_dw = ncopy; g_hung_head = head; g_hung_seq = seq;
    }

    /* Writes ELSP (both ports) under forcewake and leaves it held. */
    if (intelhd_ring_submit_execlists(carddata, engine))
        return -1;
    r->force_restore = FALSE;

    rc = -1;
    sq = r->seqno_virt;
#if INTEL_ASYNC_TEST
    if (!wrap) {
        rc = 0;   /* TEST: fire-and-forget; synchronise only at ring wrap */
    } else
#elif INTEL_ASYNC_SUBMIT
    if (g_ring_async && !wrap) {
        rc = 0;   /* async: present/readback and teardown wait on the seqno */
    } else
#endif
    {
        /* Time-based timeout: a 64 KB batch can legitimately take longer than
         * a fixed number of clflush iterations (Boy showed a false hang with a
         * 1M-iteration limit).  ~6e9 cycles is >= 2 s at 3 GHz. */
        unsigned long long t0 = ring_rdtsc(), spins = 0;
        for (;;) {
            /* Invalidate the CPU line so we observe the GPU's uncached write. */
            arosdrm_clflush((void *)sq);
            __asm__ __volatile__("mfence" ::: "memory");
            if (sq[0] == seq) { rc = 0; break; }
            if ((++spins & 0xfffff) == 0 &&
                (ring_rdtsc() - t0) > 6000000000ULL)
                break;
        }
        if (rc != 0)
            bug("[IntelHD ring] %s poll timeout: %llu cycles %llu spins seq=%lu\n",
                r->name, ring_rdtsc() - t0, spins, (unsigned long)seq);
    }

    if (rc != 0)
    {
        if (!g_rcs_hung)
        {
            ULONG j, prim = g_hung_dw;
            g_rcs_hung = 1;
            bug("[IntelHD ring] %s: GPU HANG seq=%lu dw=%lu head=0x%lx "
                "(no MMIO; engine disabled for this process)\n",
                r->name, g_hung_seq, g_hung_dw, (unsigned long)g_hung_head);
            for (j = 0; j < g_hung_dw; j++)
                if (IS_3DPRIM(g_hung_batch[j])) prim = j;
            {
                ULONG idxs[16]; int nidx = 0, k;
                for (j = 0; j + 6 < g_hung_dw; j++)
                    if (IS_3DPRIM(g_hung_batch[j])) {
                        if (nidx < 16) idxs[nidx++] = (ULONG)j;
                        else {
                            for (k = 1; k < 16; k++) idxs[k-1] = idxs[k];
                            idxs[15] = (ULONG)j;
                        }
                    }
                for (k = 0; k < nidx; k++) {
                    ULONG c = idxs[k];
                    bug("[IntelHD ring] %s draw[%lu] topo=%lu count=%lu start=%lu "
                        "inst=%lu\n", r->name, (unsigned long)c,
                        (unsigned long)(g_hung_batch[c+1] & 0x3f),
                        (unsigned long)g_hung_batch[c+2],
                        (unsigned long)g_hung_batch[c+3],
                        (unsigned long)g_hung_batch[c+4]);
                }
            }
            if (prim != g_hung_dw)
            {
                ULONG j0 = prim > 32 ? prim - 32 : 0;
                for (j = j0; j < prim + 8 && j < g_hung_dw; j += 4)
                    bug("[IntelHD ring] %s hangprim[%lu]= %08lx %08lx %08lx %08lx\n",
                        r->name, j, g_hung_batch[j],
                        j + 1 < g_hung_dw ? g_hung_batch[j + 1] : 0,
                        j + 2 < g_hung_dw ? g_hung_batch[j + 2] : 0,
                        j + 3 < g_hung_dw ? g_hung_batch[j + 3] : 0);
            }
            {
                ULONG j0 = g_hung_dw > 32 ? g_hung_dw - 32 : 0;
                for (j = j0; j + 3 < g_hung_dw; j += 4)
                    bug("[IntelHD ring] %s hangtail[%lu]= %08lx %08lx %08lx %08lx\n",
                        r->name, j, g_hung_batch[j], g_hung_batch[j + 1],
                        g_hung_batch[j + 2], g_hung_batch[j + 3]);
            }
        }
        /* Do not read GT registers, put forcewake, or reset: the bus may be
         * wedged.  Report success so the app keeps running. */
        return 0;
    }
    else
    {
        /* Success path: remember history without touching the GT.  A batch
         * can complete and the engine wedge asynchronously right after, so an
         * ELSP-status MMIO read here is exactly the access that stalls the
         * bus. */
        ULONG el = 0, eh = 0, cwr = 0;
        struct intelhd_ring_hist *h = &g_hist[g_hist_n % INTEL_RING_HIST];
        ring_forcewake_put(carddata);
        h->seq = seq; h->el_lo = el; h->el_hi = eh; h->csb_wr = cwr;
        h->tail = r->tail;
        g_hist_n++;
        return rc;
    }
    return rc;
}

/*
 * Execlists proof-of-execution: bring RCS up in execlists mode, submit a
 * MI_STORE_DWORD batch through the logical ring context, and read it back.
 */
static int intelhd_ring_test_execlists(struct IntelHDCardData *carddata, ULONG engine,
    ULONG *out_value)
{
    IntelHDRing *r;
    drm_intel_bo *res_bo = NULL;
    ULONG *res_virt = NULL, res_ggtt = 0;
    ULONG result = 0;
    int rc = -1;
    ULONG i;

    if (intelhd_ring_init_execlists(carddata, engine, 1))
        return -1;
    r = &g_rings[engine];

    if (ring_alloc(carddata, "xres", 4096, &res_bo, &res_ggtt, &res_virt))
    {
        bug("[IntelHD ring] %s execlists: result BO alloc failed\n", r->name);
        goto out;
    }
    memset(res_virt, 0, 4096);

    /* Two passes through the reusable execlists submit path (proves the
     * context is re-armed and re-submitted on the persistent ring). */
    {
        ULONG pass;
        for (pass = 0; pass < 2; pass++)
        {
            ULONG batch[5];
            ULONG val;

            batch[0] = MI_STORE_DWORD_IMM_GEN4 | MI_USE_GGTT;
            batch[1] = res_ggtt;
            batch[2] = 0;
            batch[3] = 0x0BADF00D;
            batch[4] = MI_BATCH_BUFFER_END;

            res_virt[0] = 0;
            __asm__ __volatile__("mfence" ::: "memory");

            rc = intelhd_ring_submit_buf(carddata, engine, batch,
                sizeof(batch));
            __asm__ __volatile__("mfence" ::: "memory");
            val = *(volatile ULONG *)res_virt;
            bug("[IntelHD ring] %s execlists: pass %lu rc=%d result=0x%08lx %s\n",
                r->name, pass, rc, val,
                (val == 0x0BADF00D) ? "*** GPU EXECUTED (execlists) ***"
                                    : "(no exec)");
            if (rc || val != 0x0BADF00D)
                break;
            result = val;
        }
    }

    /* Diagnostics: raise forcewake so the GT registers read correctly. */
    ring_forcewake_get(carddata);
    bug("[IntelHD ring] %s execlists: FW_ack r=0x%08lx b=0x%08lx "
        "FAULT=0x%08lx (valid=%lu gttsel=%lu type=%lu)\n",
        r->name,
        ring_read(carddata, FORCEWAKE_ACK_RENDER_GEN9),
        ring_read(carddata, FORCEWAKE_ACK_BLITTER_GEN9),
        ring_read(carddata, GEN8_RING_FAULT_REG),
        (ring_read(carddata, GEN8_RING_FAULT_REG) >> 0) & 1,
        (ring_read(carddata, GEN8_RING_FAULT_REG) >> 11) & 1,
        (ring_read(carddata, GEN8_RING_FAULT_REG) >> 1) & 3);

    bug("[IntelHD ring] %s execlists: CSB write=%lu entries=%08lx %08lx "
        "EL_LO=0x%08lx EL_HI=0x%08lx\n",
        r->name, r->hws_virt[I915_HWS_CSB_WRITE_INDEX],
        r->hws_virt[I915_HWS_CSB_BUF0_INDEX],
        r->hws_virt[I915_HWS_CSB_BUF0_INDEX + 1],
        ring_read(carddata, RING_EXECLIST_STATUS_LO(r->mmio_base)),
        ring_read(carddata, RING_EXECLIST_STATUS_LO(r->mmio_base) + 4));
    bug("[IntelHD ring] %s execlists: MI_MODE=0x%08lx MODE=0x%08lx CTL=0x%08lx "
        "HEAD=0x%08lx TAIL=0x%08lx START=0x%08lx IPEIR=0x%08lx IPEHR=0x%08lx\n",
        r->name,
        ring_read(carddata, RING_MI_MODE(r->mmio_base)),
        ring_read(carddata, RING_MODE_GEN7(r->mmio_base)),
        ring_read(carddata, RING_CTL(r->mmio_base)),
        ring_read(carddata, RING_HEAD(r->mmio_base)),
        ring_read(carddata, RING_TAIL(r->mmio_base)),
        ring_read(carddata, RING_START(r->mmio_base)),
        ring_read(carddata, RING_IPEIR(r->mmio_base)),
        ring_read(carddata, RING_IPEHR(r->mmio_base)));
    bug("[IntelHD ring] %s execlists: HWS_PGA=0x%08lx (expect 0x%08lx) "
        "reg[0x24..0x25]=%08lx %08lx\n",
        r->name, ring_read(carddata, RING_HWS_PGA(r->mmio_base)), r->hws_ggtt,
        r->reg_state[0x24], r->reg_state[0x25]);
    bug("[IntelHD ring] %s execlists: ctx_pte=0x%016llx ring_pte=0x%016llx "
        "reg[0..3]=%08lx %08lx %08lx %08lx reg[0x41..0x45]=%08lx %08lx %08lx %08lx %08lx\n",
        r->name,
        arosdrm_gtt_read_pte(r->ctx_ggtt), arosdrm_gtt_read_pte(r->ring_ggtt),
        r->reg_state[0], r->reg_state[1], r->reg_state[2], r->reg_state[3],
        r->reg_state[0x41], r->reg_state[0x42], r->reg_state[0x43],
        r->reg_state[0x44], r->reg_state[0x45]);
    ring_forcewake_put(carddata);

out:
    if (res_bo) drm_intel_bo_unreference(res_bo);
    /*
     * Intentionally do NOT intelhd_ring_fini()/free the context BO: the engine
     * may still hold the context descriptor in its ELSP queue, so unmapping the
     * GTT PTEs could fault on a later context switch. This is a test build.
     */
    if (out_value)
        *out_value = result;
    return (result == 0x0BADF00D) ? 0 : -1;
}

/*
 * End-to-end EXECBUFFER2 test: build a batch BO and submit it through the
 * real libdrm path (drm_intel_bo_mrb_exec -> drmIoctl(EXECBUFFER2) -> the HIDD
 * gpu_submit hook -> execlists ring). Proves the full RCS execbuffer wiring
 * that Mesa iris will use. Requires the hook to be registered first.
 */
#ifndef I915_EXEC_RENDER
#define I915_EXEC_RENDER (1 << 0)
#endif
#if defined(INTEL_RING_TEST)
static int intelhd_ring_test_execbuf(struct IntelHDCardData *carddata)
{
    drm_intel_bo *bat = NULL, *res = NULL;
    ULONG *bv = NULL, *rv = NULL;
    ULONG bat_ggtt = 0, res_ggtt = 0;
    int rc;

    if (intelhd_ring_init_execlists(carddata, INTEL_RING_RCS, 1))
        return -1;

    if (ring_alloc(carddata, "xbat", 4096, &bat, &bat_ggtt, &bv) ||
        ring_alloc(carddata, "xres", 4096, &res, &res_ggtt, &rv))
    {
        bug("[IntelHD ring] execbuf test: BO alloc failed\n");
        goto out;
    }
    memset(rv, 0, 4096);
    memset(bv, 0, 4096);

    bv[0] = MI_STORE_DWORD_IMM_GEN4 | MI_USE_GGTT;
    bv[1] = res_ggtt;
    bv[2] = 0;
    bv[3] = 0x0BADF00D;
    bv[4] = MI_BATCH_BUFFER_END;
    __asm__ __volatile__("mfence" ::: "memory");

    rc = drm_intel_bo_mrb_exec(bat, 5 * 4, NULL, 0, 0, I915_EXEC_RENDER);
    __asm__ __volatile__("mfence" ::: "memory");
    bug("[IntelHD ring] rcs execbuf test: rc=%d result=0x%08lx %s\n",
        rc, rv[0],
        (rv[0] == 0x0BADF00D) ? "*** EXECBUFFER2 -> RCS execlists ***" : "(no exec)");

out:
    if (res) drm_intel_bo_unreference(res);
    if (bat) drm_intel_bo_unreference(bat);
    return (rv && rv[0] == 0x0BADF00D) ? 0 : -1;
}
#endif /* INTEL_RING_TEST */

/* ------------------------------------------------------------------------- */
/* Selftest (opt-in diagnostic)                                              */
/* ------------------------------------------------------------------------- */

static int intelhd_ring_test_engine(struct IntelHDCardData *carddata, ULONG engine,
    ULONG *out_value)
{
    drm_intel_bo *res_bo = NULL, *bat_bo = NULL;
    ULONG *res_virt = NULL, *bat_virt = NULL;
    ULONG res_ggtt = 0, bat_ggtt = 0;
    ULONG result = 0;
    int rc = -1, pass;

    if (intelhd_ring_init(carddata, engine))
        return -1;

    if (ring_alloc(carddata, "res", 4096, &res_bo, &res_ggtt, &res_virt) ||
        ring_alloc(carddata, "bat", 4096, &bat_bo, &bat_ggtt, &bat_virt))
    {
        bug("[IntelHD ring] %s test: BO alloc failed\n",
            g_rings[engine].name);
        goto out;
    }
    memset(res_virt, 0, 4096);
    memset(bat_virt, 0, 4096);

    bat_virt[0] = MI_NOOP;
    bat_virt[1] = MI_STORE_DWORD_IMM_GEN4 | MI_USE_GGTT;
    bat_virt[2] = res_ggtt;
    bat_virt[3] = 0;
    bat_virt[4] = 0x0BADF00D;
    bat_virt[5] = MI_BATCH_BUFFER_END;
    __asm__ __volatile__("mfence" ::: "memory");

    {
        volatile ULONG *rv = res_virt;
        for (pass = 0; pass < 2; pass++)
        {
            rv[0] = 0;
            __asm__ __volatile__("mfence" ::: "memory");
            rc = intelhd_ring_submit(carddata, engine, bat_bo, 6 * 4);
            bug("[IntelHD ring] %s test: pass %d rc=%d result=0x%08lx %s\n",
                g_rings[engine].name, pass, rc, rv[0],
                (rv[0] == 0x0BADF00D) ? "*** GPU EXECUTED ***" : "(no exec)");
            if (rc || rv[0] != 0x0BADF00D)
                break;
        }
        result = rv[0];
    }

out:
    if (bat_bo) drm_intel_bo_unreference(bat_bo);
    if (res_bo) drm_intel_bo_unreference(res_bo);
    intelhd_ring_fini(carddata, engine);
    if (out_value)
        *out_value = result;
    return (rc == 0 && result == 0x0BADF00D) ? 0 : -1;
}

#if INTEL_RING_2D_TESTS
/*
 * Isolated GPU 2D copy self-test: fill a source bitmap with a known pattern,
 * GPU-copy it to a dest bitmap with XY_SRC_COPY_BLT, and verify the result via
 * the CPU. Isolates the BLT copy semantics from the compositor.
 */
static int intelhd_ring_test_copy(struct IntelHDCardData *carddata)
{
    drm_intel_bo *src = NULL, *dst = NULL, *bat_bo = NULL;
    ULONG *sv = NULL, *dv = NULL, *bat = NULL;
    ULONG src_ggtt = 0, dst_ggtt = 0, bat_ggtt = 0;
    const int W = 64, H = 64, PITCH = W * 4;
    int x, y, rc = -1, bad = 0;

    if (intelhd_ring_init(carddata, INTEL_RING_BCS))
        return -1;

    if (ring_alloc(carddata, "csrc", W * H * 4, &src, &src_ggtt, &sv) ||
        ring_alloc(carddata, "cdst", W * H * 4, &dst, &dst_ggtt, &dv) ||
        ring_alloc(carddata, "cbat", 4096, &bat_bo, &bat_ggtt, &bat))
    {
        bug("[IntelHD ring] copy test: BO alloc failed\n");
        goto out;
    }

    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            sv[y * W + x] = ((ULONG)y << 16) | (ULONG)x;
    /* Sentinel in dst so we can tell "no write" (0xdeadbeef stays) from
     * "stale write" (0). */
    for (x = 0; x < W * H; x++)
        dv[x] = 0xDEADBEEF;
    /* Flush the CPU's source writes to memory so the GPU (reading via the GTT)
     * sees them (CPU->GPU coherency). */
    for (x = 0; x < W * H * 4; x += 64)
        arosdrm_clflush((char *)sv + x);
    memset(bat, 0, 4096);

    bat[0] = XY_SRC_COPY_BLT_CMD_T | (8 - 2) |
             XY_SRC_COPY_BLT_WA_T | XY_SRC_COPY_BLT_WR_T;
    bat[1] = (0xCCUL << 16) | (3UL << 24) | (PITCH & 0xFFFF); /* BR13|dst_pitch */
    bat[2] = (0 << 16) | 0;                 /* dst (y1,x1) */
    bat[3] = ((ULONG)H << 16) | (ULONG)W;   /* dst (y2,x2) EXCLUSIVE */
    bat[4] = dst_ggtt;                      /* dst addr */
    bat[5] = (0 << 16) | 0;                 /* src (y1,x1) */
    bat[6] = PITCH;                         /* src pitch */
    bat[7] = src_ggtt;                      /* src addr */
    bat[8] = MI_BATCH_BUFFER_END;
    __asm__ __volatile__("mfence" ::: "memory");

    rc = intelhd_ring_submit(carddata, INTEL_RING_BCS, bat_bo, 9 * 4);
    __asm__ __volatile__("mfence" ::: "memory");
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            if (dv[y * W + x] != sv[y * W + x])
                bad++;

    bug("[IntelHD ring] copy test: rc=%d mismatches=%d/%d dst[0]=0x%08lx "
        "src[0]=0x%08lx dst[1,1]=0x%08lx\n",
        rc, bad, W * H, dv[0], sv[0], dv[1 * W + 1]);
    bug("[IntelHD ring] copy test: src_ggtt=0x%08lx src_pte=0x%016llx sv=%p "
        "dst_ggtt=0x%08lx dst_pte=0x%016llx dv=%p sv[1]=0x%08lx dv[1]=0x%08lx\n",
        src_ggtt, (unsigned long long)arosdrm_gtt_read_pte(src_ggtt), sv,
        dst_ggtt, (unsigned long long)arosdrm_gtt_read_pte(dst_ggtt), dv,
        sv[1], dv[1]);

out:
    if (bat_bo) drm_intel_bo_unreference(bat_bo);
    if (dst) drm_intel_bo_unreference(dst);
    if (src) drm_intel_bo_unreference(src);
    return (rc == 0 && bad == 0) ? 0 : -1;
}

/*
 * SNA-layout variant (xf86-video-intel sna_blt.c sna_blt_copy_one, gen<10): a
 * 12-dword XY_SRC_COPY_BLT with src_pitch at b[5], src rect at b[6], and the
 * second dst rect EXCLUSIVE (dst_y+height). Differs from the uxa 8-dword layout.
 */
static int intelhd_ring_test_copy_sna(struct IntelHDCardData *carddata)
{
    drm_intel_bo *src = NULL, *dst = NULL, *bat_bo = NULL;
    ULONG *sv = NULL, *dv = NULL, *bat = NULL;
    ULONG src_ggtt = 0, dst_ggtt = 0, bat_ggtt = 0;
    const int W = 64, H = 64, PITCH = W * 4;
    int x, y, rc = -1, bad = 0;

    if (intelhd_ring_init(carddata, INTEL_RING_BCS))
        return -1;

    if (ring_alloc(carddata, "ssrc", W * H * 4, &src, &src_ggtt, &sv) ||
        ring_alloc(carddata, "sdst", W * H * 4, &dst, &dst_ggtt, &dv) ||
        ring_alloc(carddata, "sbat", 4096, &bat_bo, &bat_ggtt, &bat))
    {
        bug("[IntelHD ring] copy-sna test: BO alloc failed\n");
        goto out;
    }

    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            sv[y * W + x] = ((ULONG)y << 16) | (ULONG)x;
    memset(dv, 0, W * H * 4);
    memset(bat, 0, 4096);

    bat[0] = XY_SRC_COPY_BLT_CMD_T | (12 - 2) |
             XY_SRC_COPY_BLT_WA_T | XY_SRC_COPY_BLT_WR_T;
    bat[1] = (0xCCUL << 16) | (3UL << 24) | (PITCH & 0xFFFF);
    bat[2] = (0 << 16) | 0;                 /* dst (y1,x1) */
    bat[3] = ((ULONG)H << 16) | (ULONG)W;   /* dst (y2,x2) exclusive */
    bat[4] = dst_ggtt;                      /* dst addr */
    bat[5] = PITCH;                         /* src pitch */
    bat[6] = (0 << 16) | 0;                 /* src rect */
    bat[7] = src_ggtt;                      /* src addr */
    bat[8] = 0; bat[9] = 0; bat[10] = 0; bat[11] = 0;
    bat[12] = MI_BATCH_BUFFER_END;
    __asm__ __volatile__("mfence" ::: "memory");

    rc = intelhd_ring_submit(carddata, INTEL_RING_BCS, bat_bo, 13 * 4);
    __asm__ __volatile__("mfence" ::: "memory");
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            if (dv[y * W + x] != sv[y * W + x])
                bad++;

    bug("[IntelHD ring] copy-sna test: rc=%d mismatches=%d/%d dst[0]=0x%08lx "
        "src[0]=0x%08lx dst[1,1]=0x%08lx\n",
        rc, bad, W * H, dv[0], sv[0], dv[1 * W + 1]);

out:
    if (bat_bo) drm_intel_bo_unreference(bat_bo);
    if (dst) drm_intel_bo_unreference(dst);
    if (src) drm_intel_bo_unreference(src);
    return (rc == 0 && bad == 0) ? 0 : -1;
}

/*
 * GPU fill self-test: fill a BO with XY_COLOR_BLT and verify via the CPU.
 * Tells us whether the BLT engine can write a bitmap at all (fills were
 * previously unverified - the on-screen "buttons" may have been CPU fallback).
 */
static int intelhd_ring_test_fill(struct IntelHDCardData *carddata)
{
    drm_intel_bo *dst = NULL, *bat_bo = NULL;
    ULONG *dv = NULL, *bat = NULL;
    ULONG dst_ggtt = 0, bat_ggtt = 0;
    const int W = 64, H = 64, PITCH = W * 4;
    const ULONG color = 0x00AABBCC;
    int x, rc = -1, bad = 0;

    if (intelhd_ring_init(carddata, INTEL_RING_BCS))
        return -1;

    if (ring_alloc(carddata, "fdst", W * H * 4, &dst, &dst_ggtt, &dv) ||
        ring_alloc(carddata, "fbat", 4096, &bat_bo, &bat_ggtt, &bat))
    {
        bug("[IntelHD ring] fill test: BO alloc failed\n");
        goto out;
    }

    for (x = 0; x < W * H; x++)
        dv[x] = 0xDEADBEEF;
    memset(bat, 0, 4096);

    /* XY_COLOR_BLT: fill (0,0)-(W-1,H-1) with `color`. */
    bat[0] = XY_COLOR_BLT_CMD_T | (6 - 2) |
             XY_COLOR_BLT_WA_T | XY_COLOR_BLT_WR_T;
    bat[1] = (0xF0UL << 16) | (3UL << 24) | (PITCH & 0xFFFF); /* ROP_P|depth|pitch */
    bat[2] = (0 << 16) | 0;                 /* (y1,x1) */
    bat[3] = ((ULONG)H << 16) | (ULONG)W;   /* (y2,x2) EXCLUSIVE */
    bat[4] = dst_ggtt;                      /* dst addr */
    bat[5] = color;
    bat[6] = MI_BATCH_BUFFER_END;
    __asm__ __volatile__("mfence" ::: "memory");

    /* Submit via MI_BATCH_BUFFER_START (separate batch BO), not inline. */
    rc = intelhd_ring_submit_batch(carddata, INTEL_RING_BCS, bat_bo, 6 * 4);
    __asm__ __volatile__("mfence" ::: "memory");
    for (x = 0; x < W * H; x++)
        if (dv[x] != color)
            bad++;

    bug("[IntelHD ring] fill test: rc=%d mismatches=%d/%d dv[0]=0x%08lx "
        "dv[mid]=0x%08lx color=0x%08lx\n",
        rc, bad, W * H, dv[0], dv[(H / 2) * W + W / 2], color);

out:
    if (bat_bo) drm_intel_bo_unreference(bat_bo);
    if (dst) drm_intel_bo_unreference(dst);
    return (rc == 0 && bad == 0) ? 0 : -1;
}
#endif /* INTEL_RING_2D_TESTS */

int intelhd_ring_selftest(struct IntelHDCardData *carddata, ULONG *out_value)
{
    ULONG ve = 0, w = 0;
    int rc_e, rc_b;

    bug("[IntelHD ring] selftest: entry\n");

    /* Dump the i915 uAPI surface iris will read at screen-create. */
    arosdrm_dump_params();

    /*
     * Legacy MI_STORE proof on the BLITTER only (a separate engine, so it does
     * not leave RCS in legacy mode), then the execlists RCS bring-up on a clean
     * render engine. The legacy RCS path is already validated (sec 49-53).
     */
    rc_b = intelhd_ring_test_engine(carddata, INTEL_RING_BCS, &w);
    rc_e = intelhd_ring_test_execlists(carddata, INTEL_RING_RCS, &ve);

    bug("[IntelHD ring] selftest: BCS rc=%d | EXECLISTS rc=%d\n", rc_b, rc_e);
    if (out_value)
        *out_value = (rc_e == 0) ? ve : w;
    return rc_e;
}

/* ------------------------------------------------------------------------- */
/* EXECBUFFER2 GPU-submit hook (registered with libdrm)                      */
/* ------------------------------------------------------------------------- */

static int hidd_gpu_submit(void *ctx, int hw_ctx_id, int is_blt,
    unsigned long long batch_ggtt, void *batch_virt, unsigned long batch_bytes)
{
    struct IntelHDCardData *cd = (struct IntelHDCardData *)ctx;
    int rc;

    (void)batch_ggtt;
    if (!cd || !batch_virt || !batch_bytes)
        return -1;
    /* Raise the GT to RP0 for this frame's render work (dropped again at
     * present time). */
    intelhd_gt_rps_busy(cd);
    /*
     * RCS (3D / Mesa iris) batches go through the execlists ring. BLT (2D)
     * stays on the libdrm software interpreter: the BCS legacy ring was found
     * unusable on Gen9 (sec 53), and 2D is parked.
     */
    if (is_blt)
        return -1;
#if INTEL_NO_GPU_SUBMIT
    bug("[IntelHD ring] gpu_submit: DISABLED (test), bytes=%lu\n", batch_bytes);
    return 0;
#else
    {
        static int _gs;
        BOOL trace = (_gs < 4);
        if (trace) { _gs++; bug("[IntelHD ring] gpu_submit enter bytes=%lu screens=%lu\n",
            batch_bytes, (unsigned long)g_pipe_screens); }
        D(bug("[IntelHD ring] gpu_submit: RCS batch bytes=%lu\n", batch_bytes));
        if (intelhd_ring_init_execlists(cd, INTEL_RING_RCS, 1))
        {
            bug("[IntelHD ring] gpu_submit: execlists init failed\n");
            return -1;
        }
        /* Select the logical render context for this iris hw_ctx_id.  Each
         * LRC owns its ring/seqno/context image and its PDP0 already points at
         * this context's PPGTT, so no software PDP0 switch is needed. */
        if (!lrc_get(cd, (ULONG)hw_ctx_id))
        {
            bug("[IntelHD ring] gpu_submit: no LRC for hw_ctx=%d\n", hw_ctx_id);
            return -1;
        }
        if (trace) bug("[IntelHD ring] gpu_submit ring ready, submitting\n");
#if INTEL_ASYNC_SUBMIT
        g_ring_async = 1;
#endif
        rc = intelhd_ring_submit_buf(cd, INTEL_RING_RCS, batch_virt,
            (ULONG)batch_bytes);
#if INTEL_ASYNC_SUBMIT
        g_ring_async = 0;
#endif
        if (trace) bug("[IntelHD ring] gpu_submit done rc=%d\n", rc);
        D(bug("[IntelHD ring] gpu_submit: rc=%d\n", rc));
    }
    return rc;
#endif
}

static void hidd_ppgtt_map(void *ctx, int hw_ctx_id, unsigned long long va,
    unsigned long long pa, unsigned long long size)
{
    intelhd_ppgtt_map((struct IntelHDCardData *)ctx, (ULONG)hw_ctx_id,
        va, pa, size);
}

/* ------------------------------------------------------------------------- */
/* Cross-context execution lock                                              */
/* ------------------------------------------------------------------------- */
/* One process may create several GL contexts/windows; each gets its own iris
 * pipe_screen and submits through the same single ring/PPGTT.  EXECBUFFER2
 * (PPGTT mapping, ring submit, completion wait) and the per-screen PPGTT reset
 * must not run concurrently, or the ring/PPGTT state is corrupted (observed as
 * a GPU hang with two windows, then the hang latch stops all rendering). */
static struct SignalSemaphore g_execLock;
static volatile int g_execLockInit;

static void exec_lock_init(void)
{
    if (g_execLockInit)
        return;
    Forbid();
    if (!g_execLockInit)
    {
        InitSemaphore(&g_execLock);
        g_execLockInit = 1;
    }
    Permit();
}

void intelhd_exec_lock(void)
{
    exec_lock_init();
    ObtainSemaphore(&g_execLock);
}

void intelhd_exec_unlock(void)
{
    ReleaseSemaphore(&g_execLock);
}

static void hidd_exec_lock(void *ctx)
{
    (void)ctx;
    intelhd_exec_lock();
}

static void hidd_exec_unlock(void *ctx)
{
    (void)ctx;
    intelhd_exec_unlock();
}

/*
 * Recycle the driver state of a destroyed iris GEM context.  The context's
 * synchronous submit already completed; free the private 32 MB PPGTT and the
 * extra-LRC slot so repeated window open/close cycles cannot exhaust the
 * 8-entry tables.  The extra LRC ring/seqno/context BOs are still intentionally
 * leaked: the engine may hold the old descriptor in an ELSP port.
 */
static void intelhd_ring_free_context(struct IntelHDCardData *carddata, ULONG id)
{
    int i;
    BOOL ppgtt_freed = FALSE, lrc_freed = FALSE;

    if (!carddata || !id)
        return;

#if INTEL_ASYNC_SUBMIT
    intelhd_ring_wait_3d(carddata);
#endif
    intelhd_exec_lock();

    primary_remove(id);

    if (id != 1)
    {
        for (i = 0; i < PPGTT_CTX_MAX; i++)
        {
            struct ihd_ppctx *c = &g_ppctx[i];

            if (!c->used || c->id != id)
                continue;
            if (g_cur_ppgtt == c)
                g_cur_ppgtt = NULL;
            if (c->gem_handle)
                arosdrm_free_private(c->gem_handle);
            memset(c, 0, sizeof(*c));
            ppgtt_freed = TRUE;
        }

        for (i = 0; i < INTEL_LRC_MAX; i++)
        {
            if (g_lrc[i].ready && g_lrc[i].ctx_id == id)
            {
                if (g_cur_lrc == &g_lrc[i])
                    g_cur_lrc = &g_rings[INTEL_RING_RCS];
                g_lrc[i].ready = FALSE;
                g_lrc[i].ctx_id = 0;
                lrc_freed = TRUE;
            }
        }
    }

    intelhd_exec_unlock();

    bug("[IntelHD ppgtt] context %lu freed%s%s%s\n", (unsigned long)id,
        (id == 1) ? " (default kept)" : "",
        ppgtt_freed ? " ppgtt" : "",
        lrc_freed ? " lrc" : "");
}

static void hidd_ctx_destroy(void *ctx, int hw_ctx_id)
{
    intelhd_ring_free_context((struct IntelHDCardData *)ctx, (ULONG)hw_ctx_id);
}

#if INTEL_ASYNC_SUBMIT
/*
 * Wait until every RCS logical context has completed up to the seqno that was
 * current when this call started.  Used at CPU readback (present), at
 * pipe-screen destroy and at the per-app PPGTT reset.  Batches within one ring
 * complete in order, so waiting for its newest seqno covers all older ones.
 */
void intelhd_ring_wait_3d(struct IntelHDCardData *carddata)
{
    struct ihd_wait {
        volatile ULONG *sq;
        ULONG           seq;
        const char     *name;
    } w[1 + INTEL_LRC_MAX];
    int n = 0, i;

    (void)carddata;
    if (g_rcs_hung)
        return;

    intelhd_exec_lock();
    if (g_rings[INTEL_RING_RCS].ready && g_rings[INTEL_RING_RCS].seqno)
    {
        w[n].sq = (volatile ULONG *)g_rings[INTEL_RING_RCS].seqno_virt;
        w[n].seq = g_rings[INTEL_RING_RCS].seqno;
        w[n].name = g_rings[INTEL_RING_RCS].name;
        n++;
    }
    for (i = 0; i < INTEL_LRC_MAX; i++)
    {
        if (g_lrc[i].ready && g_lrc[i].seqno)
        {
            w[n].sq = (volatile ULONG *)g_lrc[i].seqno_virt;
            w[n].seq = g_lrc[i].seqno;
            w[n].name = g_lrc[i].name;
            n++;
        }
    }
    intelhd_exec_unlock();

    for (i = 0; i < n; i++)
    {
        unsigned long long t0 = ring_rdtsc(), spins = 0;

        for (;;)
        {
            arosdrm_clflush((void *)w[i].sq);
            __asm__ __volatile__("mfence" ::: "memory");
            if ((LONG)(*w[i].sq - w[i].seq) >= 0)
                break;
            if ((++spins & 0xfffff) == 0 &&
                (ring_rdtsc() - t0) > 6000000000ULL)
            {
                bug("[IntelHD ring] wait_3d timeout %s seq=%lu val=%lu\n",
                    w[i].name ? w[i].name : "rcs",
                    (unsigned long)w[i].seq, (unsigned long)*w[i].sq);
                g_rcs_hung = 1;
                break;
            }
        }
    }
}
#endif

/* ------------------------------------------------------------------------- */
/* Gen9 GT frequency (RPS)                                                   */
/* ------------------------------------------------------------------------- */
/*
 * Linux i915 raises the GPU frequency through the RPS governor: hardware
 * busyness events plus a GT/PM interrupt handler that rewrites GEN6_RPNSWREQ.
 * This driver masks the GT and PM interrupts (no handler), so that governor
 * can never move the request - the GPU stays at whatever frequency the BIOS
 * left it at, which is typically low.  That is a large part of the FPS gap vs
 * Linux.
 *
 * We therefore request the maximum RP0 frequency once and mask the unhandled
 * PM events, so the request stays at RP0.  RC6 idle gating is left as the
 * BIOS configured it (a static max request only affects the active state).
 */
#define IHD_RP_STATE_CAP         0x145998  /* MCHBAR mirror + 0x5998 */
#define IHD_RPNSWREQ             0xA008
#define IHD_RC_VIDEO_FREQ        0xA00C
#define IHD_RP_DOWN_TIMEOUT      0xA010
#define IHD_RP_INTERRUPT_LIMITS  0xA014
#define IHD_RP_CONTROL           0xA024
#define IHD_RP_UP_THRESHOLD      0xA02C
#define IHD_RP_DOWN_THRESHOLD    0xA030
#define IHD_RP_UP_EI             0xA068
#define IHD_RP_DOWN_EI           0xA06C
#define IHD_RP_IDLE_HYSTERSIS    0xA070
#define IHD_PMINTRMSK            0xA168
#define IHD_GEN9_FREQ(x)         ((ULONG)(x) << 23)  /* 16.66 MHz units */
#define IHD_GT_INTERVAL_US(us)   ((((ULONG)(us)) * 3) >> 2)  /* Gen9 BC */

#ifndef INTEL_GT_RPS
#define INTEL_GT_RPS 1
#endif
/* 1 = never drop the GT request at present (keep RP0 while an app is running).
 * The per-present drop goes to RPn = min*50 MHz (300 MHz on KBL), which costs
 * far more than the idle time it saves in a continuously rendering app. */
#ifndef INTEL_GT_RPS_STATIC
#define INTEL_GT_RPS_STATIC 0
#endif

/* Dynamic request: boosted to RP0 while a frame's batches are being executed,
 * dropped to RPn at present time (the GPU is idle during CPU readback/copy
 * and the next frame's CPU draw building).  This keeps the render bursts at
 * full speed without pinning a laptop's GPU at max continuously. */
static ULONG g_gt_rps_rp0;      /* 16.66 MHz units */
static ULONG g_gt_rps_rpn;
static int   g_gt_rps_enabled;
static int   g_gt_rps_busy;

static void intelhd_gt_rps_req(struct IntelHDCardData *cd, ULONG freq, int busy)
{
    if (!g_gt_rps_enabled || g_gt_rps_busy == busy)
        return;
    g_gt_rps_busy = busy;
    ring_forcewake_get(cd);
    ring_write(cd, IHD_RPNSWREQ, IHD_GEN9_FREQ(freq));
    ring_forcewake_put(cd);
}

void intelhd_gt_rps_busy(struct IntelHDCardData *cd)
{
    intelhd_gt_rps_req(cd, g_gt_rps_rp0, 1);
}

void intelhd_gt_rps_idle(struct IntelHDCardData *cd)
{
#if INTEL_GT_RPS_STATIC
    (void)cd;
#else
    /* Called from present, outside the exec lock.  Serialise the forcewake +
     * MMIO update with submits from other windows/contexts. */
    intelhd_exec_lock();
    intelhd_gt_rps_req(cd, g_gt_rps_rpn, 0);
    intelhd_exec_unlock();
#endif
}

void intelhd_gt_rps_init(struct IntelHDCardData *carddata)
{
#if INTEL_GT_RPS
    ULONG cap, rp0_raw, rp1_raw, min_raw, rp0, rp1;
    BOOL media_fw;

    /* Only the Gen9 big-core path is validated (SKL/KBL/CFL). */
    if (carddata->Generation < 90 || carddata->Generation >= 100)
        return;

    ring_forcewake_get(carddata);
    /* The 0xA0xx RPS block is in the Gen9 Render|Media forcewake range. */
    media_fw = ring_fw_get_domain(carddata, 0xa270, 0x0d88);

    cap = ring_read(carddata, IHD_RP_STATE_CAP);
    rp0_raw = cap & 0xff;
    rp1_raw = (cap >> 8) & 0xff;
    min_raw = (cap >> 16) & 0xff;

    /* Plausibility: 50 MHz units, RP0 > 100 MHz, min/RP1 not above RP0. */
    if (cap == 0 || cap == 0xffffffff ||
        rp0_raw < 2 || rp0_raw > 120 ||
        (rp1_raw && rp1_raw > rp0_raw) || min_raw > rp0_raw)
    {
        bug("[IntelHD] GT RPS: unusable RP_STATE_CAP=0x%08lx, keeping BIOS freq\n",
            cap);
        if (media_fw)
            ring_write(carddata, 0xa270, MASKED_BIT_DISABLE(FORCEWAKE_KERNEL));
        ring_forcewake_put(carddata);
        return;
    }

    rp0 = rp0_raw * 3;   /* 50 MHz units -> Gen9 16.66 MHz units */
    rp1 = rp1_raw * 3;

    /*
     * Disable RC6 and coarse power gating.  This hand-built LRC was never
     * validated against GT state save/restore, and at the boosted frequency
     * the GT idles often between our synchronous submissions, so RC6/PG
     * transitions become frequent and can leave intermittent rendering
     * corruption (first seen in GLExcess' credits scene).  Linux's
     * gen9_disable_rc6() is exactly RC_CONTROL=0 + GEN9_PG_ENABLE=0.
     */
    {
        ULONG rc_ctl = ring_read(carddata, 0xA090);   /* GEN6_RC_CONTROL  */
        ULONG rc_pg  = ring_read(carddata, 0xA210);   /* GEN9_PG_ENABLE   */

        ring_write(carddata, 0xA090, 0);
        ring_write(carddata, 0xA210, 0);
        bug("[IntelHD] GT RPS: RC_CONTROL=0x%08lx PG_ENABLE=0x%08lx -> "
            "RC6/coarse-PG disabled\n", rc_ctl, rc_pg);
    }

    ring_write(carddata, IHD_RC_VIDEO_FREQ, IHD_GEN9_FREQ(rp1 ? rp1 : rp0));
    ring_write(carddata, IHD_RP_DOWN_TIMEOUT, IHD_GT_INTERVAL_US(1000000));
    ring_write(carddata, IHD_RP_IDLE_HYSTERSIS, 0xa);

    /* HIGH_POWER thresholds (Linux rps_set_power): upclock if >85% busy over
     * 10ms, downclock if <60% busy over 32ms. */
    ring_write(carddata, IHD_RP_UP_EI, IHD_GT_INTERVAL_US(10000));
    ring_write(carddata, IHD_RP_UP_THRESHOLD, IHD_GT_INTERVAL_US(8500));
    ring_write(carddata, IHD_RP_DOWN_EI, IHD_GT_INTERVAL_US(32000));
    ring_write(carddata, IHD_RP_DOWN_THRESHOLD, IHD_GT_INTERVAL_US(19200));

    /* No PM IRQ handler: mask the events.  The request is driven by the
     * busy/idle hooks (RP0 on submit, RPn on present). */
    ring_write(carddata, IHD_PMINTRMSK, 0xffffffff);
    ring_write(carddata, IHD_RP_INTERRUPT_LIMITS, IHD_GEN9_FREQ(rp0));

    g_gt_rps_rp0 = rp0;
    g_gt_rps_rpn = min_raw ? min_raw * 3 : (rp1 ? rp1 : rp0);
    g_gt_rps_enabled = 1;
    ring_write(carddata, IHD_RPNSWREQ, IHD_GEN9_FREQ(g_gt_rps_rpn));
    g_gt_rps_busy = 0;
    ring_write(carddata, IHD_RP_CONTROL,
        0x800  /* GEN6_RP_MEDIA_TURBO          */ |
        0x400  /* GEN6_RP_MEDIA_HW_NORMAL_MODE */ |
        0x100  /* GEN6_RP_MEDIA_IS_GFX         */ |
        0x80   /* GEN6_RP_ENABLE               */ |
        0x10   /* GEN6_RP_UP_BUSY_AVG          */ |
        0x02   /* GEN6_RP_DOWN_IDLE_AVG        */);

    bug("[IntelHD] GT RPS: cap=0x%08lx RP0=%lu MHz RP1=%lu MHz min=%lu MHz "
        "(dynamic RP0 on submit / RPn on present, PM IRQs masked)\n",
        cap, (unsigned long)rp0_raw * 50,
        (unsigned long)rp1_raw * 50, (unsigned long)min_raw * 50);

    if (media_fw)
        ring_write(carddata, 0xa270, MASKED_BIT_DISABLE(FORCEWAKE_KERNEL));
    ring_forcewake_put(carddata);
#endif
}

int intelhd_ring_register_gpu_submit(struct IntelHDCardData *carddata)
{
    if (intelhd_ring_init_execlists(carddata, INTEL_RING_RCS, 1))
    {
        bug("[IntelHD ring] register: execlists ring init failed\n");
        return -1;
    }
    arosdrm_set_gpu_submit(hidd_gpu_submit, carddata);
    arosdrm_set_ppgtt_map(hidd_ppgtt_map, carddata);
    arosdrm_set_exec_lock(hidd_exec_lock, hidd_exec_unlock, NULL);
    arosdrm_set_ctx_destroy(hidd_ctx_destroy, carddata);
    bug("[IntelHD ring] GPU execbuf hook registered (RCS execlists)\n");
#if defined(INTEL_RING_TEST)
    intelhd_ring_test_execbuf(carddata);
#endif
    return 0;
}
