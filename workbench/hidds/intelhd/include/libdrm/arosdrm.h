/*
 * Copyright 1999, 2000 Precision Insight, Inc., Cedar Park, Texas.
 * Copyright 2000 VA Linux Systems, Inc., Sunnyvale, California.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * PRECISION INSIGHT AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 */

#if !defined(AROSDRM_H)
#define AROSDRM_H

#include <drm-compat/drm_compat_types.h>
#include <uapi/drm/drm.h>

typedef unsigned int  drmSize,     *drmSizePtr;     /**< For mapped regions */
typedef void          *drmAddress, **drmAddressPtr; /**< For mapped regions */

#define drm_private
#define drm_public

typedef struct _drmLock {
    volatile unsigned int lock;
    char                      padding[60];
    /* This is big enough for most current (and future?) architectures:
       DEC Alpha:              32 bytes
       Intel Merced:           ?
       Intel P5/PPro/PII/PIII: 32 bytes
       Intel StrongARM:        32 bytes
       Intel i386/i486:        16 bytes
       MIPS:                   32 bytes (?)
       Motorola 68k:           16 bytes
       Motorola PowerPC:       32 bytes
       Sun SPARC:              32 bytes
    */
} drmLock, *drmLockPtr;

typedef struct _drmVersion {
    int     version_major;        /**< Major version */
    int     version_minor;        /**< Minor version */
    int     version_patchlevel;   /**< Patch level */
    int     name_len;             /**< Length of name buffer */
    char    *name;            /**< Name of driver */
    int     date_len;             /**< Length of date buffer */
    char    *date;                /**< User-space buffer to hold date */
    int     desc_len;             /**< Length of desc buffer */
    char    *desc;                /**< User-space buffer to hold desc */
} drmVersion, *drmVersionPtr;

extern int           drmOpen(const char *name, const char *busid);
extern int           drmClose(int fd);
extern drmVersionPtr drmGetVersion(int fd);
extern void          drmFreeVersion(drmVersionPtr);
extern int           drmCommandNone(int fd, unsigned long drmCommandIndex);
extern int           drmCommandRead(int fd, unsigned long drmCommandIndex,
                                    void *data, unsigned long size);
extern int           drmCommandWrite(int fd, unsigned long drmCommandIndex,
                                     void *data, unsigned long size);
extern int           drmCommandWriteRead(int fd, unsigned long drmCommandIndex,
                                         void *data, unsigned long size);
extern int           drmCreateContext(int fd, drm_context_t * handle);
extern int           drmDestroyContext(int fd, drm_context_t handle);
extern int           drmIoctl(int fd, unsigned long request, void *arg);

extern void          *drmMalloc(int size);
extern void          drmFree(void *pt);

/* AROS specific */
extern void *       drmMMap(int fd, uint32_t handle, VOID (*unmapped)(APTR), APTR data);
extern void         drmMUnmap(int fd, uint32_t handle);

/* Set the i915 DRM device for ioctl dispatch */
struct drm_device;
extern void         arosdrm_set_i915_device(struct drm_device *dev);

/* i915 uAPI: set the PCI device id and generation so I915_GETPARAM returns the
 * real chipset (Stage 4, for Mesa iris). */
extern void         arosdrm_set_device_id(int pci_id, int generation);
/* One-shot diagnostic dump of the iris GETPARAM surface (boot-log check). */
extern void         arosdrm_dump_params(void);

/* Set panel/connector topology once at probe time (filters the mode list) */
extern void         arosdrm_set_panel_native(BOOL is_edp, ULONG width, ULONG height);

/* Set the EDID-preferred (native) mode so it heads the connector mode list */
struct drm_mode_modeinfo;
extern void         arosdrm_set_edid_mode(const struct drm_mode_modeinfo *mode);

/* Set the full list of EDID-detailed modes for the connector (preferred first) */
extern void         arosdrm_set_edid_modes(const struct drm_mode_modeinfo *modes,
                                           int count);

/* Prefer a static mode (matching w x h) at the head of the connector mode list.
 * Used when EDID is unavailable on an external output: the BIOS-established
 * timing is then the only reliable hint of what the sink accepts. */
extern void         arosdrm_set_preferred_mode(ULONG width, ULONG height);

/* Query the preferred mode (EDID first, else the BIOS override). */
extern BOOL         arosdrm_get_preferred_mode(ULONG *width, ULONG *height);

/* Tell the EXECBUFFER2 interpreter whether the batch carries 64-bit (two-dword)
 * surface addresses. Must match the emitter decision in intel_batch.c
 * (Generation >= 100). FALSE = single 32-bit dword (Gen < 10). */
extern void         arosdrm_set_batch_wide(BOOL wide);

/* Return the GPU-visible aperture offset assigned to a GEM handle (0 if unknown) */
extern unsigned long long arosdrm_get_bo_offset(uint32_t handle);

/*
 * GTT (GPU-visible surfaces) support.
 *
 * On Gen7.5+ the GMADR aperture (BAR2, e.g. 0xd0000000) is the address window
 * the GPU sees, and the GTT page table that backs it lives in the upper half of
 * the MMIO BAR (BAR0 + BAR0_size/2). arosdrm_gtt_init() is given both mappings
 * by the HIDD probe; the GEM allocator then hands every buffer a real,
 * page-aligned aperture window and arosdrm_gtt_map() programs the matching PTEs
 * so the buffer's CPU pages become addressable at that aperture offset
 * (== bo->offset64). The PTE format is selected from the AROS generation:
 * Haswell (70) uses the 32-bit Gen6 PTE, Broadwell and later the 64-bit Gen8
 * PTE.
 *
 * arosdrm_gtt_map/unmap may be called with a NULL page table mapping (or before
 * init); in that case the window is still allocated but no PTEs are written -
 * this keeps the software-execbuffer path working on machines where the GTT
 * could not be set up.
 */
extern void         arosdrm_gtt_init(APTR mmio, APTR gtt_table,
                                     ULONG gtt_table_size,
                                     ULONG aperture_base, ULONG aperture_size,
                                     ULONG generation);
extern BOOL         arosdrm_gtt_ready(void);
extern BOOL         arosdrm_gtt_map(unsigned long long aperture_offset,
                                    IPTR phys, ULONG size);
extern void         arosdrm_gtt_unmap(unsigned long long aperture_offset,
                                      ULONG size);
extern void         arosdrm_gtt_invalidate(void);
/* Read back a GTT PTE (32-bit on Haswell, 64-bit on Gen8+) for diagnostics. */
extern unsigned long long arosdrm_gtt_read_pte(unsigned long long offset);

/* Cache-line invalidation/writeback: use the non-serializing CLFLUSHOPT when
 * the CPU supports it, otherwise CLFLUSH.  Callers must still issue an mfence
 * before the GPU may read the flushed data. */
extern int          arosdrm_use_clflushopt;   /* -1 unknown, else 0/1 */
extern int          arosdrm_clflushopt_supported(void);
/* Plain, fully ordered flush: used for the ring, seqno, PPGTT pages and the
 * display readback. */
static inline void arosdrm_clflush(void *p)
{
    __asm__ __volatile__("clflush (%0)" :: "r"(p));
}
/* Streaming flush for bulk exec-object writeback (textures/vertex/state BOs).
 * CLFLUSHOPT pipelines the writebacks; callers must still mfence before the
 * GPU may read the data. */
static inline void arosdrm_clflush_stream(void *p)
{
    int u = arosdrm_use_clflushopt;

    if (u < 0)
        u = arosdrm_clflushopt_supported();
    if (u)
        __asm__ __volatile__("clflushopt (%0)" :: "r"(p));
    else
        __asm__ __volatile__("clflush (%0)" :: "r"(p));
}

/* Diagnostic: verify the canaries wrapping every live GEM backing store and
 * report any overrun/underflow, tagging the operation that just ran. Called
 * from the ioctls and from the display copy paths to catch the wild writer. */
extern void         arosdrm_gem_check_all(const char *tag);

/*
 * Real hardware submission hook. The HIDD (which owns the GPU command ring and
 * MMIO) registers a callback; when set, EXECBUFFER2 hands the batch to it for
 * real GPU execution instead of the software BLT interpreter. If the callback
 * is NULL or returns non-zero, the software interpreter runs as a fallback.
 *
 *   ctx         - opaque (the HIDD's IntelHDCardData)
 *   is_blt      - 1 = blitter engine (I915_EXEC_BLT), 0 = render (RCS)
 *   batch_ggtt  - the batch BO's GPU-visible GTT address
 *   batch_virt  - the batch BO's CPU backing (identical memory)
 *   batch_bytes - used length of the batch
 */
typedef int (*arosdrm_gpu_submit_fn)(void *ctx, int hw_ctx_id, int is_blt,
    unsigned long long batch_ggtt, void *batch_virt, unsigned long batch_bytes);
extern void         arosdrm_set_gpu_submit(arosdrm_gpu_submit_fn fn, void *ctx);

/*
 * PPGTT mapping hook (registered by the HIDD's execlists ring). Before a real
 * GPU submit, EXECBUFFER2 calls this for every exec object so the driver can
 * map the object's GPU virtual address (iris softpin `offset`) to its physical
 * backing. This is what lets iris's zone-based addresses resolve on the GPU.
 *
 *   ctx  - opaque (the HIDD's IntelHDCardData)
 *   va   - the object's GPU virtual address (exec_object.offset)
 *   pa   - the object's physical backing (AROS GEM store)
 *   size - the object size in bytes
 */
typedef void (*arosdrm_ppgtt_map_fn)(void *ctx, int hw_ctx_id,
    unsigned long long va, unsigned long long pa, unsigned long long size);
extern void         arosdrm_set_ppgtt_map(arosdrm_ppgtt_map_fn fn, void *ctx);
/*
 * Context-destroy hook (registered by the HIDD's execlists ring).  Called when
 * iris destroys a GEM context so the driver can recycle its LRC/PPGTT slot
 * (and free the 32 MB private page-table BO) instead of leaking it until the
 * next full PPGTT reset.  ctx_id is the iris GEM context id.
 */
typedef void (*arosdrm_ctx_destroy_fn)(void *ctx, int hw_ctx_id);
extern void         arosdrm_set_ctx_destroy(arosdrm_ctx_destroy_fn fn, void *ctx);
/* Map a driver-private BO (e.g. iris scratch) into a specific hw context's
 * PPGTT.  hw_ctx_id is the iris GEM context id (execbuf.rsvd1). */
extern void         arosdrm_bo_map_ppgtt_ctx(uint32_t handle,
    unsigned long long va, unsigned long long size, int hw_ctx_id);
/* Allocate/free a private GEM BO with no GTT aperture window.  Used for the
 * driver's own per-context PPGTT page tables (the GPU reaches them by physical
 * address through PDP0, not through the aperture). */
extern void         *arosdrm_alloc_private(ULONG size, uint32_t *handle);
extern void          arosdrm_free_private(uint32_t handle);
/*
 * Execution lock (registered by the HIDD).  EXECBUFFER2 holds it around the
 * whole GPU/software execution path (PPGTT mapping + submit + completion
 * wait); arosdrm_bo_map_ppgtt() holds it around out-of-band PPGTT updates.
 * This serialises multiple GL contexts/threads sharing the HIDD's single ring.
 */
typedef void (*arosdrm_exec_lock_fn)(void *ctx);
extern void         arosdrm_set_exec_lock(arosdrm_exec_lock_fn lock,
                                          arosdrm_exec_lock_fn unlock,
                                          void *ctx);

#endif
