/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    m68kemu.library — native thunk implementations for exec and dos
*/
#include <stddef.h>
#include <stdio.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <aros/debug.h>
#include <proto/exec.h>
#if defined(__AROSEXEC_SMP__)
#include <proto/execlock.h>
#include <proto/kernel.h>
#endif
#include <aros/atomic.h>
#include <proto/locale.h>
#include <proto/utility.h>
#include <utility/date.h>
#include <graphics/gfx.h>
#include <graphics/gfxbase.h>
#include <hardware/blit.h>
#include <dos/datetime.h>
#include <dos/filehandler.h>
#include <aros/asmcall.h>
#include <proto/dos.h>
#include <dos/notify.h>
#include <dos/dosasl.h>
#include <dos/exall.h>
#include <dos/rdargs.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <devices/inputevent.h>
#include <string.h>

#include <proto/asl.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/layers.h>
#include <proto/cybergraphics.h>
#include <proto/diskfont.h>
#include <proto/keymap.h>
#include <proto/iffparse.h>
#include <cybergraphx/cybergraphics.h>
#include <diskfont/diskfont.h>
#include <diskfont/diskfonttag.h>
#include <graphics/layers.h>
#include <graphics/layersext.h>
#include <graphics/scale.h>
#include <graphics/sprite.h>
#include <graphics/text.h>
#include <graphics/videocontrol.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <intuition/screens.h>
#include <intuition/imageclass.h>
#include <intuition/intuitionbase.h>
#include <libraries/asl.h>
#include <graphics/displayinfo.h>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"

static ULONG gadget_m68k(struct M68KEmuContext *ctx, APTR native);
static void gadgets_sync_back(struct M68KEmuContext *ctx);
static void gt_strinfo_sync_one(struct M68KEmuContext *ctx, ULONG i);
static struct Gadget *gadgets_from_m68k(struct M68KEmuContext *ctx, ULONG mg, LONG n);
static struct Image *image_from_m68k(struct M68KEmuContext *ctx, ULONG mi, int depth_left);
static void image_free(struct Image *im);
static void requesters_close_window(struct M68KEmuContext *ctx, ULONG mw);
static void requester_end_on_gadgetup(struct M68KEmuContext *ctx, struct IntuiMessage *imsg);
static void menus_sync_back(struct M68KEmuContext *ctx);
static BOOL strip_detach_window(struct M68KEmuContext *ctx, struct Window *w);
static void strip_detach_native(struct M68KEmuContext *ctx, APTR node);
static void menus_free(struct M68KEmuContext *ctx, struct Menu *m);
static APTR gt_native_of(struct M68KEmuContext *ctx, ULONG m68k);
extern const struct M68KThunkEntry m68kemu_thunks_intuition_manual[];
extern const ULONG m68kemu_thunks_intuition_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_layers_manual[];
extern const ULONG m68kemu_thunks_layers_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_graphics_manual[];
extern const struct M68KThunkEntry m68kemu_thunks_gadtools_manual[];
extern const ULONG m68kemu_thunks_gadtools_manual_count;
extern const ULONG m68kemu_thunks_graphics_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_diskfont_manual[];
extern const ULONG m68kemu_thunks_diskfont_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_keymap_manual[];
extern const ULONG m68kemu_thunks_keymap_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_locale_manual[];
extern const struct M68KThunkEntry m68kemu_thunks_utility_manual[];
extern const struct M68KThunkEntry m68kemu_icon_manual[];
extern const ULONG m68kemu_icon_manual_count;
extern const ULONG m68kemu_thunks_utility_manual_count;
extern const ULONG m68kemu_thunks_locale_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_cybergraphics_manual[];
extern const ULONG m68kemu_thunks_cybergraphics_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_asl_manual[];
extern const ULONG m68kemu_thunks_asl_manual_count;
extern const struct M68KThunkEntry m68kemu_datatypes_manual[];   /* RDT1, m68kemu_boopsi.c */
extern const ULONG m68kemu_datatypes_manual_count;
extern const struct M68KThunkEntry m68kemu_thunks_iffparse_manual[];
extern const ULONG m68kemu_thunks_iffparse_manual_count;

/* ── exec.library thunks ─────────────────────────────────────────── */

/* Forward declarations for shadow helpers defined below */
ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);
void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);
void shadow_remove(struct M68KEmuContext *ctx, ULONG m68k_addr);
static ULONG setup_window_shadow(struct M68KEmuContext *ctx, struct Window *w);
ULONG m68k_window_shadow(struct M68KEmuContext *ctx, struct Window *w);
static void rp_state_out(struct M68KEmuContext *ctx, ULONG mrp, struct RastPort *rp, BOOL font);
IPTR m68k_NewObjectA(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_MakeClass(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_AddClass(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_RemoveClass(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_FreeClass(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_NextObject(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_FindClass(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_DisposeObject(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_SetAttrsA(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_GetAttr(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_SetGadgetAttrsA(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_DoGadgetMethodA(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_exec_Allocate_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_exec_CacheControl_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_exec_AllocAbs_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_exec_AllocEntry_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_dos_StrToLong_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_intuition_CurrentTime_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_intuition_DrawImageState_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_intuition_QueryOverscan_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_exec_FreeEntry_m(struct M68KEmuContext *ctx, void *cpu);
static IPTR thunk_exec_Deallocate_m(struct M68KEmuContext *ctx, void *cpu);

/* the vectors a library's jump table needs: up to its highest LVO */
static UWORD m68k_lib_vectors(const struct M68KThunkEntry *a, ULONG na, const struct M68KThunkEntry *b, ULONG nb)
{
    ULONG max = 30, i;
    for (i = 0; i < na; i++) if (a[i].lvo > max) max = a[i].lvo;
    for (i = 0; i < nb; i++) if (b[i].lvo > max) max = b[i].lvo;
    max = max / 6 + 4;
    return max > M68KEMU_MAX_LVO ? M68KEMU_MAX_LVO : (UWORD)max;
}

/* Open a library by name and return its fake base (no cpu needed) */
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *ctx, const char *name)
{
    if (!name) return 0;

    /* As in lddemon, look up the library by its file part. The caller
       still has the full path for the 68k disk loader on a miss. */
    name = (const char *)FilePart((STRPTR)name);
    if (!*name) return 0;

    ULONG base = M68KEmu_FindLibBase(ctx, name);
    if (base) return base;

    if (strcmp(name, "bsdsocket.library") == 0)
        return m68k_socket_open(ctx, name);
    if (strcmp(name, m68kemu_wb_lib.name) == 0)
        return M68KEmu_SetupLibBase(ctx, ctx->num_libs, name, m68k_lib_vectors(m68kemu_wb_lib.thunks, m68kemu_wb_lib.count, NULL, 0),
                                    m68kemu_wb_lib.thunks, m68kemu_wb_lib.count, NULL, 0);
    if (strcmp(name, m68kemu_rexx_lib.name) == 0)
        return M68KEmu_SetupLibBase(ctx, ctx->num_libs, name, m68k_lib_vectors(m68kemu_rexx_lib.thunks, m68kemu_rexx_lib.count, NULL, 0),
                                    m68kemu_rexx_lib.thunks, m68kemu_rexx_lib.count, NULL, 0);

    for (ULONG i = 0; i < m68kemu_math_libs_count; i++)
        if (strcmp(name, m68kemu_math_libs[i].name) == 0)
            return M68KEmu_SetupLibBase(ctx, ctx->num_libs, name,
                                        m68k_lib_vectors(m68kemu_math_libs[i].thunks, m68kemu_math_libs[i].count, NULL, 0),
                                        m68kemu_math_libs[i].thunks, m68kemu_math_libs[i].count,
                                        NULL, 0);

    for (ULONG i = 0; i < m68kemu_all_gen_libs_count; i++)
    {
        if (strcmp(name, m68kemu_all_gen_libs[i].name) == 0)
        {
            const struct M68KThunkEntry *manual = NULL;
            ULONG manual_count = 0;
            if (strcmp(name, "intuition.library") == 0) {
                manual = m68kemu_thunks_intuition_manual;
                manual_count = m68kemu_thunks_intuition_manual_count;
            } else if (strcmp(name, "layers.library") == 0) {
                manual = m68kemu_thunks_layers_manual;
                manual_count = m68kemu_thunks_layers_manual_count;
            } else if (strcmp(name, "graphics.library") == 0) {
                manual = m68kemu_thunks_graphics_manual;
                manual_count = m68kemu_thunks_graphics_manual_count;
            } else if (strcmp(name, "gadtools.library") == 0) {
                manual = m68kemu_thunks_gadtools_manual;
                manual_count = m68kemu_thunks_gadtools_manual_count;
            } else if (strcmp(name, "diskfont.library") == 0) {
                manual = m68kemu_thunks_diskfont_manual;
                manual_count = m68kemu_thunks_diskfont_manual_count;
            } else if (strcmp(name, "keymap.library") == 0) {
                manual = m68kemu_thunks_keymap_manual;
                manual_count = m68kemu_thunks_keymap_manual_count;
            } else if (strcmp(name, "utility.library") == 0) {
                manual = m68kemu_thunks_utility_manual;
                manual_count = m68kemu_thunks_utility_manual_count;
            } else if (strcmp(name, "icon.library") == 0) {
                manual = m68kemu_icon_manual;
                manual_count = m68kemu_icon_manual_count;
            } else if (strcmp(name, "locale.library") == 0) {
                manual = m68kemu_thunks_locale_manual;
                manual_count = m68kemu_thunks_locale_manual_count;
            } else if (strcmp(name, "commodities.library") == 0) {
                manual = m68kemu_cx_manual;
                manual_count = m68kemu_cx_manual_count;
            } else if (strcmp(name, "cybergraphics.library") == 0) {
                manual = m68kemu_thunks_cybergraphics_manual;
                manual_count = m68kemu_thunks_cybergraphics_manual_count;
            } else if (strcmp(name, "datatypes.library") == 0) {
                manual = m68kemu_datatypes_manual;
                manual_count = m68kemu_datatypes_manual_count;
            } else if (strcmp(name, "iffparse.library") == 0) {
                manual = m68kemu_thunks_iffparse_manual;
                manual_count = m68kemu_thunks_iffparse_manual_count;
            } else if (strcmp(name, "asl.library") == 0) {
                manual = m68kemu_thunks_asl_manual;
                manual_count = m68kemu_thunks_asl_manual_count;
            }
            return M68KEmu_SetupLibBase(ctx, ctx->num_libs, name,
                                        m68k_lib_vectors(manual, manual_count, m68kemu_all_gen_libs[i].thunks, m68kemu_all_gen_libs[i].count),
                                        manual, manual_count,
                                        m68kemu_all_gen_libs[i].thunks,
                                        m68kemu_all_gen_libs[i].count);
        }
    }
    return 0;
}

/* Shared lookup; only the classic entry thunks normalize the version. */
static IPTR open_library(struct M68KEmuContext *ctx, void *cpu, UWORD version)
{
    const char *name = (const char *)THUNK_PTR(1); /* A1 */
    struct M68KTaskState *ts = m68k_ts(ctx);
    if (!name) return 0;

    ULONG base = M68KEmu_OpenLibrary(ctx, name);
    if (base)
    {
        if (m68k_read16(ctx, base + M68K_LIB_VERSION) < version)
            return 0;
        if (strcmp((const char *)FilePart((STRPTR)name), "bsdsocket.library") == 0 && !m68k_socket_task_open(ctx))
            return 0;
        return base;
    }

    /* a native BOOPSI class library */
    base = m68k_open_class_library(ctx, name, version);
    if (base) return (IPTR)base;

    /* a 68k library already loaded: its own Open vector opens it again */
    for (UWORD i = 0; i < ctx->num_m68klibs; i++)
        if (!strcasecmp(ctx->m68klibs[i].name, (const char *)FilePart((STRPTR)name)))
        {
            base = ctx->m68klibs[i].base;
            if (m68k_read16(ctx, base + M68K_LIB_VERSION) < version)
                return 0;
            ts->tail_pc = ctx->m68klibs[i].reopen;
            ts->tail_d0 = version;
            ts->tail_a0 = 0;
            ts->tail_a6 = THUNK_A(6);
            return base;
        }

    /* No native library found — try loading m68k .library from LIBS: */
    base = M68KEmu_LoadM68KLibrary(ctx, name, version);
    /* Set the outer caller's A6 after the load: a manual Resident's rt_Init
       runs through M68KEmu_Call68k(), where nested tail-dispatch thunks may
       overwrite ts->tail_a6 with a non-SysBase base before returning. */
    ts->tail_a6 = THUNK_A(6);
    if (base) {
        if (ctx->trace_calls) bug("[m68kemu] Loaded m68k library %s at 0x%lx\n", name, (unsigned long)base);
        return (IPTR)base;
    }

    if (ctx->trace_calls) bug("[m68kemu] Library not found: %s\n", name);
    return 0;
}

/* -552: OpenLibrary(A1=name, D0.W=version) -> D0=library */
static IPTR thunk_exec_OpenLibrary(struct M68KEmuContext *ctx, void *cpu)
{
    return open_library(ctx, cpu, (UWORD)THUNK_D(0));
}

/* -408: OldOpenLibrary(A1=name) -> D0=library */
static IPTR thunk_exec_OldOpenLibrary(struct M68KEmuContext *ctx, void *cpu)
{
    return open_library(ctx, cpu, 0);
}

/* -162: SetIntVector(D0=intNum, A1=interrupt) -> D0=previous interrupt */
static IPTR thunk_exec_SetIntVector(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_chipset_set_int_vector(ctx, THUNK_D(0), THUNK_A(1));
}

/* -168: AddIntServer(D0=intNum, A1=interrupt) */
static IPTR thunk_exec_AddIntServer(struct M68KEmuContext *ctx, void *cpu)
{
    m68k_chipset_add_int_server(ctx, THUNK_D(0), THUNK_A(1));
    return 0;
}

/* -174: RemIntServer(D0=intNum, A1=interrupt) */
static IPTR thunk_exec_RemIntServer(struct M68KEmuContext *ctx, void *cpu)
{
    m68k_chipset_rem_int_server(ctx, THUNK_D(0), THUNK_A(1));
    return 0;
}

static IPTR cia_vector(struct M68KEmuContext *ctx, void *cpu, int chip, BOOL add)
{
    ULONG bit = (UWORD)THUNK_D(0), is = THUNK_A(1);
    return m68k_cia_vector(ctx, chip, bit, is, add);
}

static IPTR ciaa_AddICRVector(struct M68KEmuContext *ctx, void *cpu) { return cia_vector(ctx, cpu, 0, TRUE); }
static IPTR ciaa_RemICRVector(struct M68KEmuContext *ctx, void *cpu) { return cia_vector(ctx, cpu, 0, FALSE); }
static IPTR ciaa_AbleICR(struct M68KEmuContext *ctx, void *cpu) { return m68k_cia_able(ctx, 0, THUNK_D(0)); }
static IPTR ciaa_SetICR(struct M68KEmuContext *ctx, void *cpu) { return m68k_cia_set(ctx, 0, THUNK_D(0)); }
static IPTR ciab_AddICRVector(struct M68KEmuContext *ctx, void *cpu) { return cia_vector(ctx, cpu, 1, TRUE); }
static IPTR ciab_RemICRVector(struct M68KEmuContext *ctx, void *cpu) { return cia_vector(ctx, cpu, 1, FALSE); }
static IPTR ciab_AbleICR(struct M68KEmuContext *ctx, void *cpu) { return m68k_cia_able(ctx, 1, THUNK_D(0)); }
static IPTR ciab_SetICR(struct M68KEmuContext *ctx, void *cpu) { return m68k_cia_set(ctx, 1, THUNK_D(0)); }

static const struct M68KThunkEntry cia_a_tab[] = {
    { 6, ciaa_AddICRVector }, { 12, ciaa_RemICRVector }, { 18, ciaa_AbleICR }, { 24, ciaa_SetICR },
};
static const struct M68KThunkEntry cia_b_tab[] = {
    { 6, ciab_AddICRVector }, { 12, ciab_RemICRVector }, { 18, ciab_AbleICR }, { 24, ciab_SetICR },
};

/* -180: Cause(A1=interrupt): the software interrupt's code runs now, with
   A1 its is_Data and A5 its is_Code as exec calls it */
static IPTR thunk_exec_Cause(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG is = THUNK_A(1), code, data, regs[15];
    struct M68KTaskState *ts = m68k_ts(ctx);
    UWORD i;

    if (!is || !m68k_in_mem(ctx, is, 22))
        return 0;
    code = m68k_read32(ctx, is + 18);
    if (!code || !m68k_in_mem(ctx, code, 2))
        return 0;
    /* Caused while it runs: once more after it returns, as exec queues it */
    for (i = 0; i < ts->cause_depth; i++)
        if (ts->cause_is[i] == is)
        {
            ts->cause_again |= 1 << i;
            return 0;
        }
    if (ts->cause_depth >= 8)
        return 0;
    /* Keep this synchronous Cause pending in its thunk until it can start. */
    if (ctx->eng_active && ctx->eng_caller != FindTask(NULL))
    {
        if (!m68k_eng_wait_idle(ctx))
            return 0;
        code = m68k_read32(ctx, is + 18);
        if (!code || !m68k_in_mem(ctx, code, 2))
            return 0;
    }
    data = m68k_read32(ctx, is + 14);
    i = ts->cause_depth++;
    ts->cause_is[i] = is;
    do
    {
        ts->cause_again &= ~(1 << i);
        memset(regs, 0, sizeof(regs));
        regs[9] = data;
        regs[13] = code;
        regs[14] = ctx->m68k_sysbase;
        M68KEmu_Call68k(ctx, cpu, code, regs);
    } while ((ts->cause_again & (1 << i)) &&
             (!ctx->eng_active || ctx->eng_caller == FindTask(NULL) || m68k_eng_wait_idle(ctx)));
    ts->cause_depth--;
    return 0;
}

/* -498: OpenResource(A1=name) -> D0=resource. A native resource base is a
   64-bit pointer the m68k side would call into; only a thunked one is usable,
   anything else reads as absent. */
static IPTR thunk_exec_OpenResource(struct M68KEmuContext *ctx, void *cpu)
{
    const char *name = (const char *)THUNK_PTR(1);
    ULONG base;
    if (!name) return 0;
    base = M68KEmu_FindLibBase(ctx, name);
    if (!base && (!strcmp(name, "ciaa.resource") || !strcmp(name, "ciab.resource")))
    {
        const struct M68KThunkEntry *tab = name[3] == 'b' ? cia_b_tab : cia_a_tab;
        base = M68KEmu_SetupDeviceOrResource(ctx, name, m68k_lib_vectors(tab, 4, NULL, 0),
                                             tab, 4);
    }
    return (IPTR)base;
}

/* -414: CloseLibrary(A1=library) */
static IPTR thunk_exec_CloseLibrary(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG base = THUNK_A(1);

    if (base && base == M68KEmu_FindLibBase(ctx, "bsdsocket.library"))
        m68k_socket_task_close(ctx);
    return 0;
}

/* -198: AllocMem(D0=byteSize, D1=requirements) -> D0=memoryBlock */
static IPTR thunk_exec_AllocMem(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG size = THUNK_D(0);
    ULONG reqs = THUNK_D(1);
    return (IPTR)M68KEmu_HeapAlloc(ctx, size, reqs);
}

static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take);
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi);

/* A program that frees the copy of an IntuiMessage it took gives the
   message up. The copy has an entry only between the take and the reply,
   so the native message has not been replied: it is replied now and the
   entry goes. Otherwise the entry would outlive the block, and the next
   copy given the same address would find the old message first. The
   layout is looked up only for a freed address that has an entry. */
static void imsg_copy_freed(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
        {
            const struct M68KStructLayout *iml = shadow_find_layout("IntuiMessage");

            if (iml && ctx->shadow_map[i].type == iml->shadow_type)
            {
                struct Message *msg = ctx->shadow_map[i].native_ptr;
                idcmp_linked(ctx, i, TRUE);
                idcmp_collected(ctx, addr);     /* can move the entry */
                ReplyMsg(msg);
                shadow_remove(ctx, addr);
                return;
            }
        }
}

/* -210: FreeMem(A1=memoryBlock, D0=byteSize) */
static IPTR thunk_exec_FreeMem(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = THUNK_A(1);
    ULONG size = THUNK_D(0);
    imsg_copy_freed(ctx, addr);
    M68KEmu_HeapFree(ctx, addr, size);
    return 0;
}

/* -78: InitStruct(A1=initTable, A2=memory, D0=size). The 68k exec takes the
   low word of D0 as the number of bytes to clear before the table is
   applied; the table may write past them. */
static IPTR thunk_exec_InitStruct(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG tab = THUNK_A(1), mem = THUNK_A(2);
    ULONG size = THUNK_D(0) & 0xFFFF;

    if (!m68k_in_mem(ctx, tab, 1) || !m68k_in_mem(ctx, mem, size))
        return 0;
    /* no structure lives among the vectors and the emulator's cells */
    if (ctx->low_guard && mem < 0x400)
    {
        m68k_low_write_trap(ctx, mem, "InitStruct");
        return 0;
    }
    memset(ctx->mem + mem, 0, size);
    M68KEmu_InitStruct(ctx, tab, mem);
    return 0;
}

/* -84: MakeLibrary(A0=funcInit, A1=structInit, A2=libInit, D0=dataSize, D1=segList) -> D0=library;
   the library is built in the program's memory, and its init runs as 68k code */
static IPTR thunk_exec_MakeLibrary(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)M68KEmu_MakeLibrary(ctx, THUNK_A(0), THUNK_A(1), THUNK_A(2), THUNK_D(0), THUNK_D(1));
}

/* -396: AddLibrary(A1=library); void, D0 = the library as exec leaves it for 68k callers.
   A library in the program's memory is recorded by name, never put in the native LibList */
static IPTR thunk_exec_AddLibrary(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)M68KEmu_AddLibrary(ctx, THUNK_A(1));
}

/* -90: MakeFunctions(A0=target, A1=functionArray, A2=funcDispBase) -> D0=tableSize */
static IPTR thunk_exec_MakeFunctions(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)M68KEmu_MakeFunctions(ctx, THUNK_A(0), THUNK_A(1), THUNK_A(2));
}

/* -420: SetFunction(A1=library, A0=funcOffset, D0=newFunction) -> D0=oldFunction */
static IPTR thunk_exec_SetFunction(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)M68KEmu_SetFunction(ctx, THUNK_A(1), (LONG)THUNK_A(0), THUNK_D(0));
}

/* -294: FindTask(A1=name) -> D0=task */
/* the m68k Process standing in for a native task, made on first sight;
   a process's pr_MsgPort is a port the program can use */
ULONG m68k_process_of(struct M68KEmuContext *ctx, struct Task *task)
{
    const struct M68KStructLayout *layout = shadow_find_layout("Task");

    if (!task || !layout) return 0;
    /* The main task takes over the Process set up with the ExecBase. */
    if (task == ctx->emu_task && ctx->m68k_proc)
    {
        /* Guest stack switches can update the bounds directly in ThisTask. */
        ULONG lower = m68k_read32(ctx, ctx->m68k_proc + 58);
        ULONG upper = m68k_read32(ctx, ctx->m68k_proc + 62);

        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].m68k_addr == ctx->m68k_proc)
                ctx->shadow_map[i].native_ptr = task;
        shadow_sync(ctx, layout, ctx->m68k_proc, task);
        m68k_task_stack(ctx, ctx->m68k_proc, task);
        if (lower && upper)
        {
            m68k_write32(ctx, ctx->m68k_proc + 58, lower);
            m68k_write32(ctx, ctx->m68k_proc + 62, upper);
        }
        m68k_process_streams(ctx, ctx->m68k_proc, task);
        m68k_process_curdir(ctx, ctx->m68k_proc, task);
        if (task->tc_Node.ln_Type == NT_PROCESS && !shadow_lookup(ctx, ctx->m68k_proc + M68K_PR_MSGPORT))
        {
            shadow_register(ctx, ctx->m68k_proc + M68K_PR_MSGPORT, &((struct Process *)task)->pr_MsgPort,
                            shadow_find_layout("MsgPort")->shadow_type);
            m68k_process_port(ctx, ctx->m68k_proc, task);
        }
        return ctx->m68k_proc;
    }
    /* one shadow per task: programs call FindTask(NULL) in their loops */
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == task &&
            ctx->shadow_map[i].type == layout->shadow_type &&
            ((!ctx->emu_task && !ctx->main_task_reused) ||
             ctx->shadow_map[i].m68k_addr != ctx->m68k_proc))
        {
            ULONG m68k = ctx->shadow_map[i].m68k_addr;
            if (ctx->shadow_map[i].exec_task)
                return m68k;
            /* Keep bounds the guest program wrote directly in its Task. */
            ULONG lower = m68k_read32(ctx, m68k + 58);
            ULONG upper = m68k_read32(ctx, m68k + 62);

            shadow_sync(ctx, layout, m68k, task);
            m68k_task_stack(ctx, m68k, task);
            if (lower && upper)
            {
                m68k_write32(ctx, m68k + 58, lower);
                m68k_write32(ctx, m68k + 62, upper);
            }
            m68k_process_streams(ctx, m68k, task);
            m68k_process_curdir(ctx, m68k, task);
            return m68k;
        }
    ULONG m68k = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_PROCESS, 0); /* m68k Process size */
    if (!m68k) return 0;
    memset(ctx->mem + m68k, 0, M68K_SIZEOF_PROCESS);
    /* a Process that is not in the registry could not keep what belongs
       to it, and one whose port is not there could not be sent a message:
       then there is none, as when there is no memory for it */
    if (!shadow_register(ctx, m68k, task, layout->shadow_type))
    {
        M68KEmu_HeapFree(ctx, m68k, M68K_SIZEOF_PROCESS);
        return 0;
    }
    if (task->tc_Node.ln_Type == NT_PROCESS)
    {
        const struct M68KStructLayout *port = shadow_find_layout("MsgPort");

        if (!port || !shadow_register(ctx, m68k + M68K_PR_MSGPORT, &((struct Process *)task)->pr_MsgPort,
                                      port->shadow_type))
        {
            shadow_remove(ctx, m68k);
            M68KEmu_HeapFree(ctx, m68k, M68K_SIZEOF_PROCESS);
            return 0;
        }
        m68k_process_port(ctx, m68k, task);
    }
    shadow_sync(ctx, layout, m68k, task);
    m68k_write16(ctx, m68k + M68K_TC_TRAPALLOC, M68K_DEFAULT_TRAPALLOC);
    m68k_write32(ctx, m68k + M68K_TC_TRAPCODE, M68KEMU_FAULT_STUB);
    m68k_task_stack(ctx, m68k, task);
    m68k_process_streams(ctx, m68k, task);
    m68k_process_curdir(ctx, m68k, task);
    if (task->tc_Node.ln_Type == NT_PROCESS)
    {
        struct Process *proc = (struct Process *)task;

        m68k_process_windowptr(ctx, m68k, proc);
        if (proc->pr_CLI)
        {
            ULONG m68k_cli = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_CLI, 0);
            if (m68k_cli)
            {
                memset(ctx->mem + m68k_cli, 0, M68K_SIZEOF_CLI);
                m68k_write32(ctx, m68k + M68K_PR_CLI, m68k_cli >> 2);
                m68k_write32(ctx, m68k_cli + M68K_CLI_DEFAULTSTACK, 4096);
                m68k_write32(ctx, m68k_cli + M68K_CLI_MODULE, ctx->seg_start ? ((ctx->seg_start - 4) >> 2) : 1);
                if (ctx->program_name[0])
                {
                    ULONG len = (ULONG)strnlen(ctx->program_name, sizeof(ctx->program_name) - 1);
                    ULONG m68k_name = M68KEmu_HeapAlloc(ctx, len + 2, 0);
                    if (m68k_name)
                    {
                        ctx->mem[m68k_name] = (UBYTE)len;
                        memcpy(ctx->mem + m68k_name + 1, ctx->program_name, len);
                        m68k_write32(ctx, m68k_cli + M68K_CLI_COMMANDNAME, m68k_name >> 2);
                    }
                }
            }
        }
        if (ctx->m68k_argptr && task == ctx->emu_task)
            m68k_write32(ctx, m68k + M68K_PR_ARGUMENTS, ctx->m68k_argptr);
    }
    m68k_gil_publish_task(ctx, task, m68k);
    return m68k;
}

/* -294: FindTask(A1=name) -> D0=task */
static IPTR thunk_exec_FindTask(struct M68KEmuContext *ctx, void *cpu)
{
    CONST_STRPTR name = (CONST_STRPTR)THUNK_PTR(1);

    /* A 68k task is visible by its own name only while it is registered. */
    for (UWORD i = 0; name && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].exec_task)
        {
            ULONG task = ctx->shadow_map[i].m68k_addr;
            ULONG label = m68k_read32(ctx, task + M68K_TASK_NAME);

            if (m68k_in_mem(ctx, label, 1) &&
                memchr(ctx->mem + label, 0, ctx->mem_size - label) &&
                !strcmp((const char *)name, (const char *)ctx->mem + label))
                return task;
        }
    return m68k_process_of(ctx, FindTask(name));
}

static IPTR thunk_exec_FindTaskByPID_m(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_process_of(ctx, FindTaskByPID(THUNK_D(0)));
}

static IPTR thunk_dos_FindCliProc_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Process *proc = FindCliProc(THUNK_D(1));
    ULONG mproc;

    if (!proc)
        return 0;
    /* Keep FindCliProc's full Process projection, then translate its stack. */
    mproc = shadow_create_by_name(ctx, "Process", proc);
    m68k_task_stack(ctx, mproc, &proc->pr_Task);
    return mproc;
}

/* Address of a writable 68k tc_TrapAlloc field, or 0 if unavailable. */
static ULONG m68k_trapalloc_addr(struct M68KEmuContext *ctx, ULONG mtask)
{
    if (!m68k_in_mem(ctx, mtask, M68K_TC_TRAPALLOC + 2))
        return 0;
    ULONG field = mtask + M68K_TC_TRAPALLOC;
    return m68k_write_allowed(ctx, field) ? field : 0;
}

static ULONG m68k_trapalloc_field(struct M68KEmuContext *ctx)
{
    struct Task *task = FindTask(NULL);
    ULONG mtask = m68k_task_shadow(ctx, task);

    /* Refreshing a shadow writes its fields, including its stack bounds. */
    if (mtask && !m68k_trapalloc_addr(ctx, mtask))
        return 0;
    return m68k_trapalloc_addr(ctx, m68k_process_of(ctx, task));
}

/* -342: AllocTrap(D0=trapNum) -> D0=allocated trap (0..15) or -1.
   The calling task's trap mask lives in its 68k shadow. */
static IPTR thunk_exec_AllocTrap_m(struct M68KEmuContext *ctx, void *cpu)
{
    LONG req = (LONG)THUNK_D(0);
    if (req >= 16)
        return (IPTR)(ULONG)-1;

    ULONG field = m68k_trapalloc_field(ctx);
    if (!field)
        return (IPTR)(ULONG)-1;
    UWORD mask = m68k_read16(ctx, field);
    if (req < 0)
    {
        for (LONG bit = 15; bit >= 0; bit--)
        {
            UWORD m = (UWORD)(1u << bit);
            if (!(mask & m))
            {
                m68k_write16(ctx, field, (UWORD)(mask | m));
                return (IPTR)(ULONG)bit;
            }
        }
        return (IPTR)(ULONG)-1;
    }
    if (mask & (UWORD)(1u << req))
        return (IPTR)(ULONG)-1;
    m68k_write16(ctx, field, (UWORD)(mask | (UWORD)(1u << req)));
    return (IPTR)(ULONG)req;
}

/* -348: FreeTrap(D0=trapNum) */
static IPTR thunk_exec_FreeTrap_m(struct M68KEmuContext *ctx, void *cpu)
{
    LONG req = (LONG)THUNK_D(0);
    if (req < 0 || req >= 16)
        return 0;
    ULONG field = m68k_trapalloc_field(ctx);
    if (!field)
        return 0;
    UWORD mask = m68k_read16(ctx, field);
    m68k_write16(ctx, field, (UWORD)(mask & (UWORD)~(1u << req)));
    return 0;
}

/* These four Exec calls preserve all guest registers. The dispatcher puts
   the thunk result in D0, so return the caller's D0. */
/* -132: Forbid(). A task that starts a Forbid() or Disable() scope first
   lets another task's engine call return: inside the scope it could not wait
   for it. The count goes up in any case, also when the program stopped
   during the wait. */
static IPTR thunk_exec_Forbid(struct M68KEmuContext *ctx, void *cpu)
{
    if (!ctx->forbid && ctx->eng_active && ctx->eng_caller != FindTask(NULL))
        m68k_eng_wait_idle(ctx);
    ctx->forbid++;
    m68k_nest_counts(ctx);
    return THUNK_D(0);
}

/* -120: Disable() / -126: Enable(): the program's own tasks and its
   vertical blank wait; native interrupts are never turned off for it */
static IPTR thunk_exec_Disable_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (!ctx->disable && ctx->eng_active && ctx->eng_caller != FindTask(NULL))
        m68k_eng_wait_idle(ctx);
    ctx->forbid++;
    ctx->disable++;
    m68k_nest_counts(ctx);
    return THUNK_D(0);
}
static IPTR thunk_exec_Enable_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (ctx->disable > 0) { ctx->disable--; if (ctx->forbid > 0) ctx->forbid--; }
    m68k_nest_counts(ctx);
    return THUNK_D(0);
}

/* -138: Permit() */
static IPTR thunk_exec_Permit(struct M68KEmuContext *ctx, void *cpu) { if (ctx->forbid > 0) ctx->forbid--; m68k_nest_counts(ctx); return THUNK_D(0); }

/* -624: CopyMem(A0=source, A1=dest, D0=size), and -630: CopyMemQuick with
   the same registers. Both spans must lie wholly in the program's memory,
   or the copy is refused. While low_guard is active the destination follows
   the rule of the program's own writes, m68k_guest_write_guarded(): a span
   that touches the reset vectors or the emulator's stubs and cells is
   refused whole, and any other destination below 0x400 is copied to, as a
   MOVE there is carried out. The addresses are taken as they are: a shadow
   is copied as the program's own copy of the structure, which is there, and
   the native object behind a shadow or a handle is never read or written. */
static IPTR thunk_exec_CopyMem(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG from = THUNK_A(0);
    ULONG to = THUNK_A(1);
    ULONG size = THUNK_D(0);

    if (!size)
        return 0;
    if (!m68k_in_mem(ctx, from, size) || !m68k_in_mem(ctx, to, size))
    {
        m68k_log(ctx, "%s: CopyMem of %lu bytes from %08lx to %08lx is not wholly in the program's memory: not copied",
                 ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)size,
                 (unsigned long)from, (unsigned long)to);
        return 0;
    }
    if (m68k_guest_write_guarded(ctx, to, size))
    {
        /* the first byte of the span that is not the program's to write */
        m68k_low_write_trap(ctx, (to >= 8 && to < 0x100) ? 0x100 : to, "CopyMem");
        return 0;
    }
    memmove(ctx->mem + to, ctx->mem + from, size);
    return 0;
}

/* -636: CacheClearU() */
static IPTR thunk_exec_CacheClearU(struct M68KEmuContext *ctx, void *cpu) { return 0; }

/* -534: TypeOfMem(A1=address) -> D0=attributes */
static IPTR thunk_exec_TypeOfMem(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG a = THUNK_A(1);
    struct M68KHeapRegion *r;

    /* the ROM and anything past the program's memory is not RAM */
    if (a >= ctx->mem_size || (a >= M68KEMU_ROM_BASE && a < M68KEMU_ROM_END))
        return 0;
    r = M68KEmu_HeapRegion(ctx, a);
    return r->mh ? m68k_read16(ctx, r->mh + M68K_MH_ATTRIBUTES) : MEMF_PUBLIC;
}


/* Helper: translate m68k format args (big-endian packed 32-bit) to native IPTR array */
static IPTR *translate_fmt_args(struct M68KEmuContext *ctx, const char *fmt, ULONG m68k_args, int *out_count, ULONG *out_used)
{
    *out_used = 0;
    if (!fmt || !m68k_args) { *out_count = 0; return NULL; }
    int nargs = 0;
    for (const char *f = fmt; *f; f++)
        if (*f == '%' && f[1] && f[1] != '%') nargs++;
    if (!nargs) { *out_count = 0; return NULL; }

    IPTR *native = (IPTR *)AllocMem(nargs * sizeof(IPTR), MEMF_CLEAR);
    if (!native) { *out_count = 0; return NULL; }

    UBYTE *src = (UBYTE *)m68k_to_host(ctx, m68k_args), *start = src;
    int ai = 0;
    for (const char *f = fmt; *f && ai < nargs; f++) {
        if (*f != '%') continue;
        f++;
        if (*f == '%') continue;
        while (*f == '-' || *f == '+' || *f == ' ' || *f == '0' || (*f >= '1' && *f <= '9') || *f == '.') f++;
        int is_long = 0;
        if (*f == 'l') { is_long = 1; f++; }
        if (*f == 's') {
            ULONG p = ((ULONG)src[0]<<24)|((ULONG)src[1]<<16)|((ULONG)src[2]<<8)|src[3];
            src += 4;
            native[ai++] = (IPTR)m68k_to_host(ctx, p);
        } else if (*f == 'd' || *f == 'u' || *f == 'x' || *f == 'c') {
            if (is_long) {
                native[ai++] = (IPTR)(LONG)(((ULONG)src[0]<<24)|((ULONG)src[1]<<16)|((ULONG)src[2]<<8)|src[3]);
                src += 4;
            } else {
                native[ai++] = (IPTR)(WORD)((src[0]<<8)|src[1]);
                src += 2;
            }
        } else {
            native[ai++] = (IPTR)(((ULONG)src[0]<<24)|((ULONG)src[1]<<16)|((ULONG)src[2]<<8)|src[3]);
            src += 4;
        }
    }
    *out_count = nargs;
    *out_used = src - start;
    return native;
}

/*
 * Build a native RawDoFmt() datastream from the m68k one.
 *
 * RawDoFmt() fetches each argument at the width its specifier implies -
 * a WORD for %d, a LONG for %ld and a pointer for %s - and advances the
 * stream by exactly that much (see fetch_mem_arg() in rom/exec/rawdofmt.c).
 * An array of uniformly sized slots is therefore not a datastream: on
 * 64-bit every pointer slot is twice the size of the LONG the reader
 * expects, and on 32-bit a WORD is read from a slot twice its size, so
 * the reader loses sync with the second argument onwards.
 *
 * The size a slot takes is the same on both ABIs for %d (2) and %ld (4),
 * and follows the pointer for %s, so packing by specifier is correct for
 * 32-bit and 64-bit alike.
 *
 * Returns the stream, and its size through out_size for FreeMem().
 */
APTR m68k_to_native_fmt_stream(struct M68KEmuContext *ctx, const char *fmt, ULONG m68k_args, ULONG *out_size)
{
    *out_size = 0;

    if (!fmt || !m68k_args)
        return NULL;

    int nargs = 0;
    for (const char *f = fmt; *f; f++)
        if (*f == '%' && f[1] && f[1] != '%') nargs++;
    if (!nargs)
        return NULL;

    /* A pointer is the widest slot any one argument can take */
    ULONG size = nargs * sizeof(APTR);
    UBYTE *stream = (UBYTE *)AllocMem(size, MEMF_CLEAR);
    if (!stream)
        return NULL;

    UBYTE *src = (UBYTE *)m68k_to_host(ctx, m68k_args);
    UBYTE *dst = stream;
    int ai = 0;

    for (const char *f = fmt; *f && ai < nargs; f++) {
        if (*f != '%') continue;
        f++;
        if (*f == '%') continue;
        while (*f == '-' || *f == '+' || *f == ' ' || *f == '0' || (*f >= '1' && *f <= '9') || *f == '.') f++;
        int is_long = 0;
        if (*f == 'l') { is_long = 1; f++; }

        if (*f == 's' || *f == 'b') {
            /* m68k passes a 32bit address - hand over the host one */
            ULONG p = ((ULONG)src[0]<<24)|((ULONG)src[1]<<16)|((ULONG)src[2]<<8)|src[3];
            src += 4;
            APTR hostptr = (*f == 's') ? m68k_to_host(ctx, p) : (APTR)(IPTR)p;
            CopyMem(&hostptr, dst, sizeof(APTR));
            dst += sizeof(APTR);
        } else if (*f == 'd' || *f == 'u' || *f == 'x' || *f == 'c') {
            if (is_long) {
                ULONG v = ((ULONG)src[0]<<24)|((ULONG)src[1]<<16)|((ULONG)src[2]<<8)|src[3];
                src += 4;
                CopyMem(&v, dst, sizeof(ULONG));
                dst += sizeof(ULONG);
            } else {
                UWORD v = (UWORD)((src[0]<<8)|src[1]);
                src += 2;
                CopyMem(&v, dst, sizeof(UWORD));
                dst += sizeof(UWORD);
            }
        } else {
            ULONG v = ((ULONG)src[0]<<24)|((ULONG)src[1]<<16)|((ULONG)src[2]<<8)|src[3];
            src += 4;
            CopyMem(&v, dst, sizeof(ULONG));
            dst += sizeof(ULONG);
        }
        ai++;
    }

    *out_size = size;
    return stream;
}

/* The formatted text goes through the program's PutChProc, a 68k routine
   called with D0=char and A3=putData, the terminating NUL included: a stub
   in the program's memory loops over the text after the thunk.  The text
   is in a block of the program's memory, its size first, that the stub
   frees: A0 is the block, D0 the result the caller gets */
static ULONG fmt_stub(struct M68KEmuContext *ctx)
{
    static const UWORD code[] =
    {
        0x48E7, 0x303C,                 /* movem.l d2-d3/a2-a5,-(sp) */
        0x2600,                         /* move.l d0,d3             */
        0x2A48,                         /* movea.l a0,a5            */
        0x49ED, 0x0004,                 /* lea 4(a5),a4             */
        0x7000,                         /* loop: moveq #0,d0        */
        0x101C,                         /* move.b (a4)+,d0          */
        0x2400,                         /* move.l d0,d2             */
        0x4E92,                         /* jsr (a2)                 */
        0x4A82,                         /* tst.l d2                 */
        0x66F4,                         /* bne.b loop               */
        0x2015,                         /* move.l (a5),d0           */
        0x224D,                         /* movea.l a5,a1            */
        0x2C78, 0x0004,                 /* movea.l 4.w,a6           */
        0x4EAE, 0xFF2E,                 /* jsr FreeMem(a6)          */
        0x2003,                         /* move.l d3,d0             */
        0x4CDF, 0x3C0C,                 /* movem.l (sp)+,d2-d3/a2-a5 */
        0x4E75                          /* rts                      */
    };
    ULONG s = ctx->fmt_stub, i;

    if (s)
        return s;
    if (!(s = M68KEmu_HeapAlloc(ctx, sizeof(code), MEMF_CLEAR)))
        return 0;
    for (i = 0; i < sizeof(code) / sizeof(code[0]); i++)
        m68k_write16(ctx, s + i * 2, code[i]);
    m68k_engine_invalidate(ctx);
    ctx->fmt_stub = s;
    return s;
}

/* The text of fmt with its arguments, written to out when it fits in room;
   returns its length */
static ULONG fmt_text(const char *fmt, IPTR *args, int n, char *out, ULONG room)
{
    const char *f = fmt;
    ULONG len = 0;
    int ai = 0;

    while (*f)
    {
        if (*f == '%' && f[1] != '%')
        {
            const char *start = f++;
            char spec[32], *dst;
            int slen, r;

            while (*f == '-' || *f == '+' || *f == ' ' || *f == '0' ||
                   (*f >= '1' && *f <= '9') || *f == '.') f++;
            if (*f == 'l') f++;
            if (*f) f++;
            slen = f - start;
            if (slen >= (int)sizeof(spec)) slen = (int)sizeof(spec) - 1;
            memcpy(spec, start, slen);
            spec[slen] = 0;
            dst = out && len < room ? out + len : NULL;
            r = ai < n ? snprintf(dst, dst ? room - len : 0, spec, args[ai++])
                       : snprintf(dst, dst ? room - len : 0, "%s", spec);
            if (r > 0) len += r;
        }
        else
        {
            if (out && len + 1 < room) out[len] = *f;
            len++;
            f += *f == '%' ? 2 : 1;
        }
    }
    if (out && room) out[len < room ? len : room - 1] = 0;
    return len;
}

/* -522: RawDoFmt(A0=fmt, A1=dataStream, A2=putProc, A3=putData) -> D0=next data */
static IPTR thunk_exec_RawDoFmt(struct M68KEmuContext *ctx, void *cpu)
{
    const char *fmt = (const char *)THUNK_PTR(0);
    ULONG m68k_args = THUNK_A(1), putProc = THUNK_A(2), used = 0, len, blk, stub;
    UBYTE *putData = (UBYTE *)THUNK_PTR(3);
    IPTR *args;
    char *buf;
    int n = 0;

    if (!fmt) return 0;
    args = m68k_args ? translate_fmt_args(ctx, fmt, m68k_args, &n, &used) : NULL;
    len = fmt_text(fmt, args, n, NULL, 0);
    if ((buf = AllocMem(len + 1, MEMF_ANY)))
        fmt_text(fmt, args, n, buf, len + 1);
    if (args) FreeMem(args, n * sizeof(IPTR));
    if (!buf) return 0;

    if (putProc)
    {
        if (m68k_in_mem(ctx, putProc, 2) && (stub = fmt_stub(ctx)) &&
            (blk = M68KEmu_HeapAlloc(ctx, len + 5, 0)))
        {
            struct M68KTaskState *ts = m68k_ts(ctx);

            m68k_write32(ctx, blk, len + 5);
            memcpy(ctx->mem + blk + 4, buf, len + 1);
            ts->tail_pc = stub;
            ts->tail_d0 = m68k_args + used;
            ts->tail_a0 = blk;
            ts->tail_a6 = THUNK_A(6);
        }
    }
    else if (putData)
        memcpy(putData, buf, len + 1);
    FreeMem(buf, len + 1);
    return m68k_args + used;
}

/* The program's semaphores live in its memory and work between its tasks
   (m68kemu_tasks.c); a system semaphore it found is used natively */
/* -558: InitSemaphore(A0=semaphore) */
static IPTR thunk_exec_InitSemaphore(struct M68KEmuContext *ctx, void *cpu) { m68k_sem_init(ctx, THUNK_A(0)); return 0; }

/* -564: ObtainSemaphore(A0=semaphore) */
static IPTR thunk_exec_ObtainSemaphore(struct M68KEmuContext *ctx, void *cpu) { m68k_sem_obtain(ctx, THUNK_A(0), FALSE, FALSE); return 0; }

/* -570: ReleaseSemaphore(A0=semaphore) */
static IPTR thunk_exec_ReleaseSemaphore(struct M68KEmuContext *ctx, void *cpu) { m68k_sem_release(ctx, THUNK_A(0)); return 0; }

/* -576: AttemptSemaphore(A0) */
static IPTR thunk_exec_AttemptSemaphore(struct M68KEmuContext *ctx, void *cpu) { return m68k_sem_obtain(ctx, THUNK_A(0), FALSE, TRUE); }

/* -582: ObtainSemaphoreList(A0=list) / -588: ReleaseSemaphoreList(A0=list) */
static IPTR thunk_exec_ObtainSemaphoreList(struct M68KEmuContext *ctx, void *cpu) { m68k_sem_list(ctx, THUNK_A(0), TRUE); return 0; }
static IPTR thunk_exec_ReleaseSemaphoreList(struct M68KEmuContext *ctx, void *cpu) { m68k_sem_list(ctx, THUNK_A(0), FALSE); return 0; }

/* -678: ObtainSemaphoreShared(A0) / -720: AttemptSemaphoreShared(A0) */
static IPTR thunk_exec_ObtainSemaphoreShared(struct M68KEmuContext *ctx, void *cpu) { m68k_sem_obtain(ctx, THUNK_A(0), TRUE, FALSE); return 0; }
static IPTR thunk_exec_AttemptSemaphoreShared(struct M68KEmuContext *ctx, void *cpu) { return m68k_sem_obtain(ctx, THUNK_A(0), TRUE, TRUE); }

/* -600: AddSemaphore(A1) / -606: RemSemaphore(A1): a name table for FindSemaphore */
static IPTR thunk_exec_AddSemaphore(struct M68KEmuContext *ctx, void *cpu)
{
    int i;
    for (i = 0; i < 16; i++)
        if (!ctx->pubsems[i]) { ctx->pubsems[i] = THUNK_A(1); break; }
    return 0;
}

static IPTR thunk_exec_RemSemaphore(struct M68KEmuContext *ctx, void *cpu)
{
    int i;
    for (i = 0; i < 16; i++)
        if (ctx->pubsems[i] == THUNK_A(1)) ctx->pubsems[i] = 0;
    return 0;
}

/* -594: FindSemaphore(A1=name): the program's own first, then the system's */
static IPTR thunk_exec_FindSemaphore(struct M68KEmuContext *ctx, void *cpu)
{
    const char *name = (const char *)THUNK_PTR(1);
    struct SignalSemaphore *ss;
    int i;
    if (!name) return 0;
    for (i = 0; i < 16; i++)
        if (ctx->pubsems[i])
        {
            ULONG np = m68k_read32(ctx, ctx->pubsems[i] + 10);   /* ln_Name */
            if (np && strcmp((const char *)m68k_to_host(ctx, np), name) == 0) return ctx->pubsems[i];
        }
    ss = FindSemaphore((STRPTR)name);
    return ss ? m68k_bptr_out(ctx, (BPTR)ss) : 0;
}

/* -354: AddPort(A1=port): a port in the program's memory becomes a public
   one of the program: its message list is made empty, as exec does, and
   its name goes to a table for FindPort. A shadow of the MsgPort layout,
   as CreateMsgPort() gives, goes to the same table: FindPort reads the name
   the program put in its copy. Its messages are in the native list, which
   stays as it is, and so does the copy. Any other shadow is left as it is,
   also a port registered by hand (a window's UserPort, the twin of a reply
   port): the copy of a UserPort goes with ModifyIDCMP. So is a port below
   0x400 while low_guard is active. */
static IPTR thunk_exec_AddPort(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mp = THUNK_A(1), l = mp + 20;
    BOOL native = FALSE;
    int i;

    if (!m68k_in_mem(ctx, mp, 34))
        return 0;
    for (UWORD s = 0; s < ctx->num_shadows; s++)
        if (ctx->shadow_map[s].m68k_addr == mp)
        {
            const struct M68KStructLayout *layout = shadow_find_layout("MsgPort");

            if (!layout || ctx->shadow_map[s].type != layout->shadow_type)
                return 0;
            native = TRUE;
            break;
        }
    if (!native)
    {
        if (ctx->low_guard && mp < 0x400)
        {
            m68k_low_write_trap(ctx, mp, "AddPort");
            return 0;
        }
        ctx->mem[mp + 8] = NT_MSGPORT;              /* ln_Type */
        m68k_write32(ctx, l + 0, l + 4);            /* mp_MsgList: lh_Head */
        m68k_write32(ctx, l + 4, 0);                /* lh_Tail */
        m68k_write32(ctx, l + 8, l);                /* lh_TailPred */
        ctx->mem[l + 12] = NT_MESSAGE;              /* lh_Type */
    }
    for (i = 0; i < 16; i++)
        if (ctx->pubports[i] == mp)
            return 0;
    for (i = 0; i < 16; i++)
        if (!ctx->pubports[i]) { ctx->pubports[i] = mp; return 0; }
    m68k_log(ctx, "%s: more than 16 public ports: FindPort will not find the next one",
             ctx->program_name[0] ? ctx->program_name : "68k program");
    return 0;
}

/* -360: RemPort(A1=port) */
static IPTR thunk_exec_RemPort(struct M68KEmuContext *ctx, void *cpu)
{
    int i;
    for (i = 0; i < 16; i++)
        if (ctx->pubports[i] == THUNK_A(1)) ctx->pubports[i] = 0;
    return 0;
}

/* -390: FindPort(A1=name): the program's own first, then the system's */
static IPTR thunk_exec_FindPort(struct M68KEmuContext *ctx, void *cpu)
{
    const char *name = (const char *)m68k_to_host(ctx, THUNK_A(1));
    struct MsgPort *port;
    int i;

    if (!name) return 0;
    for (i = 0; i < 16; i++)
        if (ctx->pubports[i])
        {
            ULONG np = m68k_read32(ctx, ctx->pubports[i] + 10);  /* ln_Name */
            const char *pn = np ? (const char *)m68k_to_host(ctx, np) : NULL;
            if (pn && strcmp(pn, name) == 0) return ctx->pubports[i];
        }
    port = FindPort((CONST_STRPTR)name);
    return port ? shadow_create_by_name(ctx, "MsgPort", port) : 0;
}

/* -654: CreateIORequest(A0=port, D0=size): the request is the program's,
   of the size it asks for, in its memory, where OpenDevice takes it */
static IPTR thunk_exec_CreateIORequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG port = THUNK_A(0), size = THUNK_D(0), io;

    if (!port || size < 32 || size > 0xFFFF)
        return 0;
    if (!(io = M68KEmu_HeapAlloc(ctx, size, MEMF_PUBLIC | MEMF_CLEAR)))
        return 0;
    ctx->mem[io + 8] = NT_REPLYMSG;             /* ln_Type */
    m68k_write32(ctx, io + 14, port);           /* mn_ReplyPort */
    m68k_write16(ctx, io + 18, (UWORD)size);    /* mn_Length */
    return io;
}

/* -660: DeleteIORequest(A0=ioRequest): one of CreateIORequest, by its
   mn_Length; a request still open on a device is refused, a request the
   program got from the system goes back to it, and a shadow of another
   structure is left untouched */
static IPTR thunk_exec_DeleteIORequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG io = THUNK_A(0);

    if (!io)
        return 0;
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].m68k == io && ctx->ioreqs[i].native)
        {
            m68k_release_copy(ctx, &ctx->ioreqs[i]);
            break;
        }
    /* Release can drop the program lock. A peer may have evicted the
       copy or rebound the address while we waited. */
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].m68k == io && ctx->ioreqs[i].native)
        {
            m68k_log(ctx, "%s: DeleteIORequest(%08lx) while request is in use: ignored",
                     ctx->program_name[0] ? ctx->program_name : "68k program",
                     (unsigned long)io);
            return 0;
        }
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == io)
        {
            const struct M68KStructLayout *layout = shadow_find_layout("IORequest");

            if (layout && ctx->shadow_map[i].type == layout->shadow_type &&
                ctx->shadow_map[i].native_ptr)
            {
                APTR native = ctx->shadow_map[i].native_ptr;

                DeleteIORequest(native);
                shadow_destroy(ctx, layout, io);
            }
            return 0;
        }
    if (m68k_in_mem(ctx, io, 32))
    {
        ULONG size = m68k_read16(ctx, io + 18);
        if (size >= 32 && m68k_in_mem(ctx, io, size))
            M68KEmu_HeapFree(ctx, io, size);
    }
    return 0;
}

/* -282: AddTask(A1=task, A2=initialPC, A3=finalPC) -> D0=task */
static IPTR thunk_exec_AddTask_m(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_exec_AddTask(ctx, THUNK_A(1), THUNK_A(2), THUNK_A(3));
}

/* A Task passed to Exec must have a live Task/Process shadow (or native
   handle). Unmapped program RAM or another kind of shadow reusing the
   address (such as a MsgPort) is refused. */
static struct Task *m68k_native_task(struct M68KEmuContext *ctx, ULONG addr)
{
    const struct M68KStructLayout *tl, *pl;

    if (!addr)
        return NULL;
    if (addr >= M68KEMU_HANDLE_BASE)
        return (struct Task *)m68k_to_host_or_shadow(ctx, addr);
    tl = shadow_find_layout("Task");
    pl = shadow_find_layout("Process");
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
        {
            UWORD type = ctx->shadow_map[i].type;

            if (ctx->shadow_map[i].exec_task ||
                (tl && type == tl->shadow_type) ||
                (pl && type == pl->shadow_type))
                return (struct Task *)ctx->shadow_map[i].native_ptr;
        }
    return NULL;
}

/* -300: SetTaskPri(A1=task, D0=priority) -> D0=old priority */
static IPTR thunk_exec_SetTaskPri_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = THUNK_A(1);
    struct Task *task = addr ? m68k_native_task(ctx, addr) : FindTask(NULL);
    BYTE priority = (BYTE)THUNK_D(0);
    BYTE old;

    if (!task)
        return 0;
    old = SetTaskPri(task, priority);
    if (!addr)
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].exec_task && ctx->shadow_map[i].native_ptr == task)
            {
                addr = ctx->shadow_map[i].m68k_addr;
                break;
            }
    if (m68k_is_exec_task(ctx, addr))
        ctx->mem[addr + M68K_TASK_PRI] = (UBYTE)priority;
    return (IPTR)old;
}

/* -288: RemTask(A1=task): stop the calling CPU or another AddTask runner. */
static IPTR thunk_exec_RemTask_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG t = THUNK_A(1);

    if (!t || t == m68k_process_of(ctx, FindTask(NULL)))
    {
        M68KEmu_StopCpu(ctx, cpu);
        return 0;
    }
    if (m68k_exec_RemTask(ctx, cpu, t))
        return 0;
    m68k_log(ctx, "%s: RemTask of another task is not supported yet",
             ctx->program_name[0] ? ctx->program_name : "68k program");
    return 0;
}


/* Pools come from the containment heap. The header keeps the pool's memory
   flags and a list of its allocations, so DeletePool frees them all:
     pool:  requirements, 'POOL', first
     each:  next, prev (0 = first), size, 0, then the memory */
#define POOL_MAGIC 0x504F4F4C
#define POOL_HDR   16

static BOOL is_pool(struct M68KEmuContext *ctx, ULONG pool)
{
    return m68k_in_mem(ctx, pool, 12) && m68k_read32(ctx, pool + 4) == POOL_MAGIC;
}

/* -696: CreatePool(D0=requirements, D1=puddleSize, D2=threshSize) -> D0=pool */
static IPTR thunk_exec_CreatePool(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG pool = M68KEmu_HeapAlloc(ctx, 12, 0);
    if (pool)
    {
        m68k_write32(ctx, pool, THUNK_D(0));
        m68k_write32(ctx, pool + 4, POOL_MAGIC);
        m68k_write32(ctx, pool + 8, 0);
    }
    return pool;
}

/* -708: AllocPooled(A0=poolHeader, D0=memSize) -> D0=memory */
static IPTR thunk_exec_AllocPooled(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG size = THUNK_D(0), pool = THUNK_A(0), b, first;

    if (!is_pool(ctx, pool) || !size || size > ctx->mem_size)
        return 0;
    b = M68KEmu_HeapAlloc(ctx, POOL_HDR + size, m68k_read32(ctx, pool));
    if (!b)
        return 0;
    first = m68k_read32(ctx, pool + 8);
    m68k_write32(ctx, b, first);
    m68k_write32(ctx, b + 4, 0);
    m68k_write32(ctx, b + 8, size);
    m68k_write32(ctx, b + 12, 0);
    if (first)
        m68k_write32(ctx, first + 4, b);
    m68k_write32(ctx, pool + 8, b);
    return b + POOL_HDR;
}

static void pool_unlink_free(struct M68KEmuContext *ctx, ULONG pool, ULONG b)
{
    ULONG next = m68k_read32(ctx, b), prev = m68k_read32(ctx, b + 4);

    if (prev)
        m68k_write32(ctx, prev, next);
    else
        m68k_write32(ctx, pool + 8, next);
    if (next)
        m68k_write32(ctx, next + 4, prev);
    M68KEmu_HeapFree(ctx, b, POOL_HDR + m68k_read32(ctx, b + 8));
}

/* -714: FreePooled(A0=poolHeader, A1=memory, D0=memSize) */
static IPTR thunk_exec_FreePooled(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG pool = THUNK_A(0), mem = THUNK_A(1);

    if (is_pool(ctx, pool) && mem >= POOL_HDR && mem <= ctx->mem_size)
        pool_unlink_free(ctx, pool, mem - POOL_HDR);
    return 0;
}

/* -702: DeletePool(A0=poolHeader) */
static IPTR thunk_exec_DeletePool(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG pool = THUNK_A(0), b;

    if (!is_pool(ctx, pool))
        return 0;
    while ((b = m68k_read32(ctx, pool + 8)))
        pool_unlink_free(ctx, pool, b);
    m68k_write32(ctx, pool + 4, 0);
    M68KEmu_HeapFree(ctx, pool, 12);
    return 0;
}

/* -684: AllocVec(D0=byteSize, D1=requirements) -> D0=memory */
static IPTR thunk_exec_AllocVec(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG size = THUNK_D(0);
    return (IPTR)M68KEmu_HeapAlloc(ctx, size, THUNK_D(1));
}

/* -690: FreeVec(A1=memoryBlock) */
static IPTR thunk_exec_FreeVec(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = THUNK_A(1);
    if (addr)
    {
        imsg_copy_freed(ctx, addr);
        M68KEmu_HeapFree(ctx, addr, 0);
    }
    return 0;
}

/* -216: AvailMem(D1=requirements) -> D0=size */
static IPTR thunk_exec_AvailMem(struct M68KEmuContext *ctx, void *cpu)
{
    return M68KEmu_HeapAvail(ctx, THUNK_D(1));
}







/* ── Shadow struct helpers ─────────────────────────────────────── */

ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type)
{
    if (ctx->num_shadows < M68KEMU_MAX_SHADOWS) {
        /* a slot that a removal vacated carries nothing over */
        memset(&ctx->shadow_map[ctx->num_shadows], 0, sizeof(ctx->shadow_map[0]));
        ctx->shadow_map[ctx->num_shadows].m68k_addr = m68k_addr;
        ctx->shadow_map[ctx->num_shadows].native_ptr = native;
        ctx->shadow_map[ctx->num_shadows].type = type;
        ctx->num_shadows++;
        return m68k_addr;
    }
    if (!ctx->shadow_full_logged)
    {
        ctx->shadow_full_logged = TRUE;
        /* which kinds fill it, for the report */
        UWORD count[512] = { 0 }, top = 0, top2 = 0;
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            count[ctx->shadow_map[i].type & 511]++;
        for (UWORD t = 1; t < 512; t++)
        {
            if (count[t] > count[top]) { top2 = top; top = t; }
            else if (count[t] > count[top2]) top2 = t;
        }
        m68k_log(ctx, "%s: more than %u live library objects (messages not replied?), further ones refused; most are type %u (%u) and %u (%u)",
                 ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned)M68KEMU_MAX_SHADOWS,
                 (unsigned)top, (unsigned)count[top], (unsigned)top2, (unsigned)count[top2]);
    }
    return 0;
}

void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m68k_addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

void shadow_remove(struct M68KEmuContext *ctx, ULONG m68k_addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m68k_addr) {
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            return;
        }
}



/* intuition -204: OpenWindow(A0=newWindow) -> D0=window */
/* A window the program sized from the outside grows by what the decoration's
   borders take beyond the classic ones, so its contents still fit. */
/* the last occurrence: OpenWindowTagList lets a later tag win */
static struct TagItem *tag_find(struct TagItem *t, Tag tag)
{
    struct TagItem *found = NULL;
    for (int k = 0; t && k < 256; k++, t++)
    {
        if (t->ti_Tag == TAG_DONE) break;
        if (t->ti_Tag == TAG_MORE) { t = (struct TagItem *)t->ti_Data - 1; continue; }
        if (t->ti_Tag == tag) found = t;
    }
    return found;
}

/* ASL requesters expose the native results through a program shadow. The
   allocation records are private, since the program can edit its fields. */
#define ASL_STRING_LIMIT 4096

struct M68KAslString
{
    ULONG addr;
    ULONG size;
};

struct M68KAslArgs
{
    ULONG count;
    ULONG addr;
    ULONG size;
    BPTR lock;
};

struct M68KAslRequester
{
    struct M68KAslRequester *next;
    const struct M68KStructLayout *layout;
    APTR native;
    ULONG type;
    ULONG m68k;
    struct M68KAslString strings[3];
    struct M68KAslPenState pens;
    ULONG args, args_size;
    BPTR args_lock;
};

static void asl_drop_strings(struct M68KEmuContext *ctx, struct M68KAslRequester *req)
{
    for (unsigned i = 0; i < sizeof(req->strings) / sizeof(req->strings[0]); i++)
        if (req->strings[i].addr)
        {
            M68KEmu_HeapFree(ctx, req->strings[i].addr, req->strings[i].size);
            req->strings[i].addr = 0;
            req->strings[i].size = 0;
        }
}

static ULONG asl_string_length(CONST_STRPTR str)
{
    ULONG len = 0;

    if (!str)
        return 0;
    while (len < ASL_STRING_LIMIT - 1 && str[len])
        len++;
    return len;
}

/* Keep the existing program block and address when the native text matches;
   otherwise allocate a fresh copy without touching the old one yet. */
static BOOL asl_stage_string(struct M68KEmuContext *ctx,
                             const struct M68KAslString *old,
                             CONST_STRPTR str,
                             struct M68KAslString *out,
                             BOOL *reused)
{
    ULONG len, addr;

    out->addr = 0;
    out->size = 0;
    *reused = FALSE;
    if (!str)
        return TRUE;
    len = asl_string_length(str);
    if (old->addr && old->size == len + 1 &&
        (!len || memcmp(ctx->mem + old->addr, str, len) == 0) &&
        ctx->mem[old->addr + len] == 0)
    {
        *out = *old;
        *reused = TRUE;
        return TRUE;
    }
    addr = M68KEmu_HeapAlloc(ctx, len + 1, 0);
    if (!addr)
        return FALSE;
    if (len)
        memcpy(ctx->mem + addr, str, len);
    ctx->mem[addr + len] = 0;
    out->addr = addr;
    out->size = len + 1;
    return TRUE;
}

static void asl_rollback_strings(struct M68KEmuContext *ctx,
                                 const struct M68KAslString staged[3],
                                 const BOOL reused[3])
{
    for (unsigned i = 0; i < 3; i++)
        if (staged[i].addr && !reused[i])
            M68KEmu_HeapFree(ctx, staged[i].addr, staged[i].size);
}

static void asl_retire_args_lock(struct M68KEmuContext *ctx,
                                 const struct M68KAslRequester *req)
{
    BPTR lock = req->args_lock;

    if (lock == BNULL)
        return;
    for (const struct M68KAslRequester *other = ctx->asl_requesters; other; other = other->next)
        if (other != req && other->args_lock == lock)
            return;
    m68k_lock_retire(ctx, lock);
}

static void asl_drop_args(struct M68KEmuContext *ctx, struct M68KAslRequester *req)
{
    if (req->type != ASL_FileRequest)
        return;

    asl_retire_args_lock(ctx, req);
    req->args_lock = BNULL;
    if (req->args)
    {
        M68KEmu_HeapFree(ctx, req->args, req->args_size);
        req->args = 0;
        req->args_size = 0;
    }
    m68k_write32(ctx, req->m68k + 32, 0);
    m68k_write32(ctx, req->m68k + 36, 0);
}

/* Allocate and populate a new program WBArg block and borrow its drawer lock
   without touching the requester's previous block or lock handle. */
static BOOL asl_stage_args(struct M68KEmuContext *ctx,
                           const struct M68KAslRequester *req,
                           struct M68KAslArgs *out)
{
    const struct FileRequester *fr = req->native;
    const struct WBArg *args = fr->fr_ArgList;
    ULONG count, size, addr, name, lock;

    out->count = 0;
    out->addr = 0;
    out->size = 0;
    out->lock = BNULL;
    if (!args || fr->fr_NumArgs <= 0)
        return TRUE;

    count = (ULONG)fr->fr_NumArgs;
    if (count > ((ULONG)-1) / 8)
        return FALSE;
    /* The 68k WBArgs are followed by their strings in the same allocation. */
    size = count * 8;
    for (ULONG i = 0; i < count; i++)
        if (args[i].wa_Name)
        {
            ULONG need = asl_string_length((CONST_STRPTR)args[i].wa_Name) + 1;

            if (need > ((ULONG)-1) - size)
                return FALSE;
            size += need;
        }
    addr = M68KEmu_HeapAlloc(ctx, size, 0);
    if (!addr)
        return FALSE;
    lock = m68k_lock_borrowed(ctx, args[0].wa_Lock);
    if (!lock && args[0].wa_Lock != BNULL)
    {
        M68KEmu_HeapFree(ctx, addr, size);
        return FALSE;
    }

    name = addr + count * 8;
    for (ULONG i = 0; i < count; i++)
    {
        m68k_write32(ctx, addr + i * 8, args[i].wa_Lock ? lock : 0);
        if (args[i].wa_Name)
        {
            ULONG len = asl_string_length((CONST_STRPTR)args[i].wa_Name);

            m68k_write32(ctx, addr + i * 8 + 4, name);
            if (len)
                memcpy(ctx->mem + name, args[i].wa_Name, len);
            name += len;
            ctx->mem[name++] = 0;
        }
        else
            m68k_write32(ctx, addr + i * 8 + 4, 0);
    }
    out->count = count;
    out->addr = addr;
    out->size = size;
    out->lock = lock ? args[0].wa_Lock : BNULL;
    return TRUE;
}

static BOOL asl_sync(struct M68KEmuContext *ctx, struct M68KAslRequester *req,
                     struct TagItem *tags, BOOL accepted)
{
    ULONG m = req->m68k, userdata_off;
    struct TagItem *userdata = tag_find(tags, ASLFR_UserData);
    struct M68KAslString next[3] = { { 0, 0 }, { 0, 0 }, { 0, 0 } };
    struct M68KAslArgs next_args = { 0, 0, 0, BNULL };
    BOOL reused[3] = { FALSE, FALSE, FALSE };

    /* Phase 1: allocate all changed strings and, on OK, the new WBArg block
       and borrowed lock before touching any existing program state. */
    switch (req->type)
    {
        case ASL_FileRequest:
        {
            const struct FileRequester *fr = req->native;

            if (!asl_stage_string(ctx, &req->strings[0], fr->fr_File, &next[0], &reused[0]) ||
                !asl_stage_string(ctx, &req->strings[1], fr->fr_Drawer, &next[1], &reused[1]) ||
                !asl_stage_string(ctx, &req->strings[2], fr->fr_Pattern, &next[2], &reused[2]) ||
                (accepted && !asl_stage_args(ctx, req, &next_args)))
            {
                asl_rollback_strings(ctx, next, reused);
                /* Native AslRequest() already released this requester's hold
                   on the previous drawer lock. Clear the old fr_ArgList. */
                if (accepted)
                    asl_drop_args(ctx, req);
                return FALSE;
            }
            break;
        }
        case ASL_FontRequest:
        {
            const struct FontRequester *fo = req->native;

            if (!asl_stage_string(ctx, &req->strings[0], fo->fo_Attr.ta_Name, &next[0], &reused[0]))
            {
                asl_rollback_strings(ctx, next, reused);
                return FALSE;
            }
            if (fo->fo_TAttr.tta_Name != fo->fo_Attr.ta_Name &&
                !asl_stage_string(ctx, &req->strings[1], fo->fo_TAttr.tta_Name, &next[1], &reused[1]))
            {
                asl_rollback_strings(ctx, next, reused);
                return FALSE;
            }
            break;
        }
        case ASL_ScreenModeRequest:
            break;
        default:
            return FALSE;
    }

    /* Phase 2: swap in staged strings, free replaced ones, write fields. */
    for (unsigned i = 0; i < 3; i++)
    {
        if (req->strings[i].addr && !reused[i])
            M68KEmu_HeapFree(ctx, req->strings[i].addr, req->strings[i].size);
        req->strings[i] = next[i];
    }

    switch (req->type)
    {
        case ASL_FileRequest:
        {
            const struct FileRequester *fr = req->native;

            m68k_write32(ctx, m + 4, req->strings[0].addr);
            m68k_write32(ctx, m + 8, req->strings[1].addr);
            m68k_write16(ctx, m + 22, fr->fr_LeftEdge);
            m68k_write16(ctx, m + 24, fr->fr_TopEdge);
            m68k_write16(ctx, m + 26, fr->fr_Width);
            m68k_write16(ctx, m + 28, fr->fr_Height);
            if (accepted)
            {
                if (req->args_lock != next_args.lock)
                    asl_retire_args_lock(ctx, req);
                if (req->args)
                    M68KEmu_HeapFree(ctx, req->args, req->args_size);
                req->args = next_args.addr;
                req->args_size = next_args.size;
                req->args_lock = next_args.lock;
                m68k_write32(ctx, m + 32, next_args.count);
                m68k_write32(ctx, m + 36, next_args.addr);
            }
            m68k_write32(ctx, m + 52, req->strings[2].addr);
            userdata_off = 40;
            break;
        }
        case ASL_FontRequest:
        {
            const struct FontRequester *fo = req->native;
            ULONG name = req->strings[0].addr;
            ULONG tname = fo->fo_TAttr.tta_Name == fo->fo_Attr.ta_Name ? name : req->strings[1].addr;

            m68k_write32(ctx, m + 8, name);
            m68k_write16(ctx, m + 12, fo->fo_Attr.ta_YSize);
            ctx->mem[m + 14] = fo->fo_Attr.ta_Style;
            ctx->mem[m + 15] = fo->fo_Attr.ta_Flags;
            ctx->mem[m + 16] = fo->fo_FrontPen;
            ctx->mem[m + 17] = fo->fo_BackPen;
            ctx->mem[m + 18] = fo->fo_DrawMode;
            m68k_write16(ctx, m + 24, fo->fo_LeftEdge);
            m68k_write16(ctx, m + 26, fo->fo_TopEdge);
            m68k_write16(ctx, m + 28, fo->fo_Width);
            m68k_write16(ctx, m + 30, fo->fo_Height);
            m68k_write32(ctx, m + 32, tname);
            m68k_write16(ctx, m + 36, fo->fo_TAttr.tta_YSize);
            ctx->mem[m + 38] = fo->fo_TAttr.tta_Style;
            ctx->mem[m + 39] = fo->fo_TAttr.tta_Flags;
            m68k_write32(ctx, m + 40, 0); /* native ASL leaves tta_Tags unset */
            userdata_off = 20;
            break;
        }
        case ASL_ScreenModeRequest:
        {
            const struct ScreenModeRequester *sm = req->native;

            m68k_write32(ctx, m, sm->sm_DisplayID);
            m68k_write32(ctx, m + 4, sm->sm_DisplayWidth);
            m68k_write32(ctx, m + 8, sm->sm_DisplayHeight);
            m68k_write16(ctx, m + 12, sm->sm_DisplayDepth);
            m68k_write16(ctx, m + 14, sm->sm_OverscanType);
            m68k_write16(ctx, m + 16, sm->sm_AutoScroll);
            m68k_write32(ctx, m + 18, sm->sm_BitMapWidth);
            m68k_write32(ctx, m + 22, sm->sm_BitMapHeight);
            m68k_write16(ctx, m + 26, sm->sm_LeftEdge);
            m68k_write16(ctx, m + 28, sm->sm_TopEdge);
            m68k_write16(ctx, m + 30, sm->sm_Width);
            m68k_write16(ctx, m + 32, sm->sm_Height);
            m68k_write16(ctx, m + 34, sm->sm_InfoOpened);
            m68k_write16(ctx, m + 36, sm->sm_InfoLeftEdge);
            m68k_write16(ctx, m + 38, sm->sm_InfoTopEdge);
            m68k_write16(ctx, m + 40, sm->sm_InfoWidth);
            m68k_write16(ctx, m + 42, sm->sm_InfoHeight);
            userdata_off = 44;
            break;
        }
        default:
            return FALSE;
    }

    /* A tag is an explicit update. Otherwise the program owns this field. */
    if (userdata)
        m68k_write32(ctx, m + userdata_off, (ULONG)userdata->ti_Data);
    return TRUE;
}

static struct M68KAslRequester **asl_find(struct M68KEmuContext *ctx, ULONG addr)
{
    struct M68KAslRequester **link = &ctx->asl_requesters;

    while (*link && (*link)->m68k != addr)
        link = &(*link)->next;
    return link;
}

static void asl_free(struct M68KEmuContext *ctx, struct M68KAslRequester **link)
{
    struct M68KAslRequester *req = *link;

    *link = req->next;
    asl_drop_args(ctx, req);
    FreeAslRequest(req->native);
    asl_drop_strings(ctx, req);
    shadow_destroy(ctx, req->layout, req->m68k);
    FreeVec(req);
}

void m68k_asl_cleanup(struct M68KEmuContext *ctx)
{
    while (ctx->asl_requesters)
        asl_free(ctx, &ctx->asl_requesters);
}

static ULONG asl_alloc(struct M68KEmuContext *ctx, ULONG type, ULONG tag_addr)
{
    const char *name;
    const struct M68KStructLayout *layout;
    struct M68KAslPenState pens = { 0, 0, 32, 32 };
    struct TagItem *tags;
    struct M68KAslRequester *req;
    APTR native;
    ULONG m;

    switch (type)
    {
        case ASL_FileRequest:       name = "FileRequester"; break;
        case ASL_FontRequest:       name = "FontRequester"; break;
        case ASL_ScreenModeRequest: name = "ScreenModeRequester"; break;
        default:
            SetIoErr(0); /* ASL rejects unknown types */
            return 0;
    }
    layout = shadow_find_layout(name);
    if (!layout)
        return 0;

    tags = m68k_to_native_asl_taglist(ctx, tag_addr,
                                      type == ASL_FontRequest ? &pens : NULL);
    if (tag_addr && !tags)
    {
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }
    native = AllocAslRequest(type, tags);
    if (!native)
    {
        free_native_taglist(tags);
        return 0;
    }
    req = AllocVec(sizeof(*req), MEMF_CLEAR);
    m = req ? M68KEmu_HeapAlloc(ctx, layout->m68k_size, MEMF_CLEAR) : 0;
    if (!m || !shadow_register(ctx, m, native, layout->shadow_type))
    {
        if (m)
            M68KEmu_HeapFree(ctx, m, layout->m68k_size);
        if (req)
            FreeVec(req);
        FreeAslRequest(native);
        free_native_taglist(tags);
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }

    req->next = ctx->asl_requesters;
    req->layout = layout;
    req->native = native;
    req->type = type;
    req->m68k = m;
    req->pens = pens;
    ctx->asl_requesters = req;
    if (!asl_sync(ctx, req, tags, TRUE))
    {
        asl_free(ctx, &ctx->asl_requesters);
        m = 0;
    }
    free_native_taglist(tags);
    if (!m)
        SetIoErr(ERROR_NO_FREE_STORE);
    return m;
}

static BOOL asl_request(struct M68KEmuContext *ctx, ULONG addr, ULONG tag_addr)
{
    struct M68KAslRequester *req = *asl_find(ctx, addr);
    struct M68KAslPenState pens;
    struct TagItem *tags;
    BOOL result;

    if (!req)
        return FALSE;
    pens = req->pens;
    tags = m68k_to_native_asl_taglist(ctx, tag_addr,
                                      req->type == ASL_FontRequest ? &pens : NULL);
    if (tag_addr && !tags)
    {
        SetIoErr(ERROR_NO_FREE_STORE);
        return FALSE;
    }
    result = AslRequest(req->native, tags);
    req->pens = pens;
    if (!asl_sync(ctx, req, tags, result))
    {
        SetIoErr(ERROR_NO_FREE_STORE);
        result = FALSE;
    }
    free_native_taglist(tags);
    return result;
}

static IPTR thunk_asl_AllocFileRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)cpu;
    return asl_alloc(ctx, ASL_FileRequest, 0);
}

static IPTR thunk_asl_AllocAslRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    return asl_alloc(ctx, THUNK_D(0), THUNK_A(0));
}

static IPTR thunk_asl_FreeAslRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KAslRequester **link = asl_find(ctx, THUNK_A(0));

    if (*link)
        asl_free(ctx, link);
    return 0;
}

static IPTR thunk_asl_RequestFile_m(struct M68KEmuContext *ctx, void *cpu)
{
    return asl_request(ctx, THUNK_A(0), 0);
}

static IPTR thunk_asl_AslRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    return asl_request(ctx, THUNK_A(0), THUNK_A(1));
}

static IPTR thunk_asl_AbortAslRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KAslRequester *req = *asl_find(ctx, THUNK_A(0));

    if (req)
        AbortAslRequest(req->native);
    return 0;
}

static IPTR thunk_asl_ActivateAslRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KAslRequester *req = *asl_find(ctx, THUNK_A(0));

    if (req)
        ActivateAslRequest(req->native);
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_asl_manual[] = {
    { 30, thunk_asl_AllocFileRequest_m },
    { 36, thunk_asl_FreeAslRequest_m },
    { 42, thunk_asl_RequestFile_m },
    { 48, thunk_asl_AllocAslRequest_m },
    { 54, thunk_asl_FreeAslRequest_m },
    { 60, thunk_asl_AslRequest_m },
    { 78, thunk_asl_AbortAslRequest_m },
    { 84, thunk_asl_ActivateAslRequest_m },
};
const ULONG m68kemu_thunks_asl_manual_count = sizeof(m68kemu_thunks_asl_manual) / sizeof(struct M68KThunkEntry);

static void classic_grow(struct M68KEmuContext *ctx, struct TagItem *tags)
{
    struct TagItem *ti, *w, *h, *f;
    struct Screen *scr = NULL, *locked = NULL;
    struct DrawInfo *dri;
    ULONG flags;
    WORD dw, dh;

    ctx->grow_dw = ctx->grow_dh = 0;
    if (!ctx->classic_borders || !tags)
        return;
    if ((ti = tag_find(tags, WA_Borderless)) && ti->ti_Data)
        return;
    if ((f = tag_find(tags, WA_Flags)) && (f->ti_Data & WFLG_BORDERLESS))
        return;
    w = tag_find(tags, WA_InnerWidth) ? NULL : tag_find(tags, WA_Width);
    h = tag_find(tags, WA_InnerHeight) ? NULL : tag_find(tags, WA_Height);
    if (!w && !h)
        return;
    if ((ti = tag_find(tags, WA_CustomScreen)) && ti->ti_Data)
        scr = (struct Screen *)ti->ti_Data;
    else if ((ti = tag_find(tags, WA_PubScreen)) && ti->ti_Data)
        scr = (struct Screen *)ti->ti_Data;
    else
        scr = locked = LockPubScreen(NULL);
    if (!scr)
        return;
    dw = (scr->WBorLeft - M68K_CLASSIC_WBORLEFT) + (scr->WBorRight - M68K_CLASSIC_WBORRIGHT);
    dh = (scr->WBorTop - M68K_CLASSIC_WBORTOP) + (scr->WBorBottom - M68K_CLASSIC_WBORBOTTOM);
    /* a sizing gadget sets its border: ask the decoration for its size, as
       Intuition does, against the classic hires gadget's */
    flags = f ? f->ti_Data : 0;
    if ((ti = tag_find(tags, WA_SizeGadget))) flags = ti->ti_Data ? flags | WFLG_SIZEGADGET : flags & ~WFLG_SIZEGADGET;
    if ((ti = tag_find(tags, WA_SizeBRight)) && ti->ti_Data) flags |= WFLG_SIZEBRIGHT;
    if ((ti = tag_find(tags, WA_SizeBBottom)) && ti->ti_Data) flags |= WFLG_SIZEBBOTTOM;
    if ((flags & WFLG_SIZEGADGET) && !(flags & (WFLG_SIZEBRIGHT | WFLG_SIZEBBOTTOM)))
        flags |= WFLG_SIZEBRIGHT;
    if ((flags & WFLG_SIZEGADGET) && (dri = GetScreenDrawInfo(scr)))
    {
        IPTR sw = 0, sh = 0;
        Object *im = NewObject(NULL, SYSICLASS, SYSIA_DrawInfo, (IPTR)dri, SYSIA_Which, SIZEIMAGE,
                               SYSIA_Size, (scr->Flags & SCREENHIRES) ? SYSISIZE_MEDRES : SYSISIZE_LOWRES, TAG_DONE);
        if (im)
        {
            GetAttr(IA_Width, im, &sw);
            GetAttr(IA_Height, im, &sh);
            DisposeObject(im);
        }
        FreeScreenDrawInfo(scr, dri);
        if ((WORD)sw < scr->WBorRight) sw = scr->WBorRight;
        if ((WORD)sh < scr->WBorBottom) sh = scr->WBorBottom;
        if (flags & WFLG_SIZEBRIGHT)
            dw += ((WORD)sw - M68K_CLASSIC_SIZEWIDTH) - (scr->WBorRight - M68K_CLASSIC_WBORRIGHT);
        if (flags & WFLG_SIZEBBOTTOM)
            dh += ((WORD)sh - M68K_CLASSIC_SIZEHEIGHT) - (scr->WBorBottom - M68K_CLASSIC_WBORBOTTOM);
    }
    if (w && dw > 0) { w->ti_Data += dw; ctx->grow_dw = dw; }
    if (h && dh > 0) { h->ti_Data += dh; ctx->grow_dh = dh; }
    if (locked)
        UnlockPubScreen(NULL, locked);
}

/* remember what classic_grow added to the window just opened */
static void grow_note(struct M68KEmuContext *ctx, struct Window *w)
{
    int i;
    if (!w || (!ctx->grow_dw && !ctx->grow_dh))
        return;
    for (i = 0; i < M68KEMU_MAX_GROWN; i++)
        if (!ctx->grown[i].win)
        {
            ctx->grown[i].win = w;
            ctx->grown[i].dw = ctx->grow_dw;
            ctx->grown[i].dh = ctx->grow_dh;
            return;
        }
}

static void grow_of(struct M68KEmuContext *ctx, struct Window *w, WORD *dw, WORD *dh)
{
    int i;
    *dw = *dh = 0;
    for (i = 0; i < M68KEMU_MAX_GROWN; i++)
        if (ctx->grown[i].win == w)
        {
            *dw = ctx->grown[i].dw;
            *dh = ctx->grown[i].dh;
            return;
        }
}

static void grow_forget(struct M68KEmuContext *ctx, struct Window *w)
{
    int i;
    for (i = 0; i < M68KEMU_MAX_GROWN; i++)
        if (ctx->grown[i].win == w)
            ctx->grown[i].win = NULL;
}

/* NewWindow fields as tags; title and screen strings point into m68k memory */
static int newwindow_tags(struct M68KEmuContext *ctx, ULONG nw, struct TagItem *t)
{
    ULONG m68k_title  = m68k_read32(ctx, nw + M68K_NW_TITLE);
    ULONG m68k_screen = m68k_read32(ctx, nw + M68K_NW_SCREEN);
    struct Screen *scr = m68k_screen ? (struct Screen *)shadow_lookup(ctx, m68k_screen) : NULL;
    ULONG m68k_gadgets, m68k_check;
    struct Gadget *g;
    struct Image *img;
    int n = 0;

    t[n].ti_Tag = WA_Left;      t[n++].ti_Data = (IPTR)(WORD)m68k_read16(ctx, nw + M68K_NW_LEFTEDGE);
    t[n].ti_Tag = WA_Top;       t[n++].ti_Data = (IPTR)(WORD)m68k_read16(ctx, nw + M68K_NW_TOPEDGE);
    t[n].ti_Tag = WA_Width;     t[n++].ti_Data = (IPTR)(WORD)m68k_read16(ctx, nw + M68K_NW_WIDTH);
    t[n].ti_Tag = WA_Height;    t[n++].ti_Data = (IPTR)(WORD)m68k_read16(ctx, nw + M68K_NW_HEIGHT);
    t[n].ti_Tag = WA_DetailPen; t[n++].ti_Data = ctx->mem[nw + M68K_NW_DETAILPEN];
    t[n].ti_Tag = WA_BlockPen;  t[n++].ti_Data = ctx->mem[nw + M68K_NW_BLOCKPEN];
    t[n].ti_Tag = WA_IDCMP;     t[n++].ti_Data = m68k_read32(ctx, nw + M68K_NW_IDCMPFLAGS);
    t[n].ti_Tag = WA_Flags;     t[n++].ti_Data = m68k_read32(ctx, nw + M68K_NW_FLAGS);
    t[n].ti_Tag = WA_Title;     t[n++].ti_Data = (IPTR)(m68k_title ? m68k_to_host(ctx, m68k_title) : NULL);
    if (scr) { t[n].ti_Tag = WA_CustomScreen; t[n++].ti_Data = (IPTR)scr; }
    t[n].ti_Tag = WA_MinWidth;  t[n++].ti_Data = (IPTR)(WORD)m68k_read16(ctx, nw + M68K_NW_MINWIDTH);
    t[n].ti_Tag = WA_MinHeight; t[n++].ti_Data = (IPTR)(WORD)m68k_read16(ctx, nw + M68K_NW_MINHEIGHT);
    t[n].ti_Tag = WA_MaxWidth;  t[n++].ti_Data = m68k_read16(ctx, nw + M68K_NW_MAXWIDTH);
    t[n].ti_Tag = WA_MaxHeight; t[n++].ti_Data = m68k_read16(ctx, nw + M68K_NW_MAXHEIGHT);
    if ((m68k_gadgets = m68k_read32(ctx, nw + M68K_NW_FIRSTGADGET)) && (g = gadgets_from_m68k(ctx, m68k_gadgets, -1)))
    {
        t[n].ti_Tag = WA_Gadgets; t[n++].ti_Data = (IPTR)g;
    }
    if ((m68k_check = m68k_read32(ctx, nw + M68K_NW_CHECKMARK)) && (img = image_from_m68k(ctx, m68k_check, 16)))
    {
        t[n].ti_Tag = WA_Checkmark; t[n++].ti_Data = (IPTR)img;
    }
    t[n].ti_Tag = TAG_DONE;
    return n;
}

/* Only the program's OpenWindow and OpenWindowTagList vectors come here.
   BOOPSI also uses m68k_window_shadow. The Window is registered first. */
static ULONG program_window_shadow(struct M68KEmuContext *ctx, struct Window *w)
{
    UWORD slot = ctx->num_shadows;
    ULONG mw = m68k_window_shadow(ctx, w);
    if (mw && slot < ctx->num_shadows && ctx->shadow_map[slot].m68k_addr == mw)
        ctx->shadow_map[slot].program_window = TRUE;
    return mw;
}

/* intuition -204: OpenWindow(A0=newWindow) -> D0=window */
static IPTR thunk_intuition_OpenWindow(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG nw = THUNK_A(0);
    struct TagItem t[20];
    struct Window *w;

    if (!nw) return 0;
    newwindow_tags(ctx, nw, t);
    classic_grow(ctx, t);
    w = OpenWindowTagList(NULL, t);
    grow_note(ctx, w);
    if (ctx->trace_calls)
        bug("[m68kemu] OpenWindow %ld,%ld %ldx%ld idcmp %08lx flags %08lx -> %p\n",
            (long)(WORD)t[0].ti_Data, (long)(WORD)t[1].ti_Data, (long)(WORD)t[2].ti_Data,
            (long)(WORD)t[3].ti_Data, (unsigned long)t[6].ti_Data, (unsigned long)t[7].ti_Data, w);
    if (ctx->trace_calls && w)
        bug("[m68kemu]   borders %d %d %d %d, screen WBor %d %d %d %d bar %d font %d\n",
            w->BorderLeft, w->BorderTop, w->BorderRight, w->BorderBottom,
            w->WScreen->WBorLeft, w->WScreen->WBorTop, w->WScreen->WBorRight, w->WScreen->WBorBottom,
            w->WScreen->BarHeight, w->WScreen->Font ? w->WScreen->Font->ta_YSize : -1);
    if (!w) return 0;
    return (IPTR)program_window_shadow(ctx, w);
}

/* Shared with native window classes. */
ULONG m68k_window_shadow(struct M68KEmuContext *ctx, struct Window *w)
{
    ULONG mw = setup_window_shadow(ctx, w);
    if (!mw) CloseWindow(w);
    return mw;
}

/* A shared IDCMP port: the program set Window->UserPort itself (its own port,
   another window's, or NULL before closing). Give the native window the same. */
static void window_userport_in(struct M68KEmuContext *ctx, ULONG mw, struct Window *w)
{
    ULONG mport = m68k_read32(ctx, mw + M68K_WIN_USERPORT);
    struct MsgPort *port = NULL;
    BOOL own;

    if (mport && !(port = (struct MsgPort *)shadow_lookup(ctx, mport)))
        port = m68k_port_twin(ctx, mport, &own);
    m68k_port_twin_pin(ctx, port);
    w->UserPort = port;
}

/* The window's UserPort as an m68k MsgPort; it comes and goes with ModifyIDCMP */
static void window_userport_sync(struct M68KEmuContext *ctx, ULONG mw, struct Window *w)
{
    ULONG mport = m68k_read32(ctx, mw + M68K_WIN_USERPORT);

    if (mport && shadow_lookup(ctx, mport) != w->UserPort)
    {
        shadow_remove(ctx, mport);
        M68KEmu_HeapFree(ctx, mport, M68K_SIZEOF_MSGPORT);
        m68k_write32(ctx, mw + M68K_WIN_USERPORT, 0);
        mport = 0;
    }
    if (w->UserPort && !mport && (mport = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_MSGPORT, 0)))
    {
        /* programs Wait() on 1 << mp_SigBit themselves */
        memset(ctx->mem + mport, 0, M68K_SIZEOF_MSGPORT);
        ctx->mem[mport + 8]  = NT_MSGPORT;
        ctx->mem[mport + 14] = w->UserPort->mp_Flags;
        ctx->mem[mport + 15] = w->UserPort->mp_SigBit;
        m68k_write32(ctx, mport + 20, mport + 24);
        m68k_write32(ctx, mport + 28, mport + 20);
        shadow_register(ctx, mport, w->UserPort, 4);
        m68k_write32(ctx, mw + M68K_WIN_USERPORT, mport);
    }
}

/* 0 when the program's heap has no room: the window stays open then, for
   the caller to free as it was made */
static ULONG setup_window_shadow(struct M68KEmuContext *ctx, struct Window *w)
{
    /* m68k Window shadow */
    ULONG mw = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_WINDOW_SHADOW, MEMF_CLEAR);
    if (!mw) return 0;
    shadow_register(ctx, mw, w, M68K_SHADOW_WINDOW);

    /* Sync scalar fields */
    m68k_write16(ctx, mw + M68K_WIN_LEFTEDGE, (UWORD)w->LeftEdge);
    m68k_write16(ctx, mw + M68K_WIN_TOPEDGE,  (UWORD)w->TopEdge);
    {
        WORD dw, dh;
        grow_of(ctx, w, &dw, &dh);
        m68k_write16(ctx, mw + M68K_WIN_WIDTH,  (UWORD)(w->Width - dw));
        m68k_write16(ctx, mw + M68K_WIN_HEIGHT, (UWORD)(w->Height - dh));
    }
    m68k_write16(ctx, mw + M68K_WIN_MOUSEY,   (UWORD)w->MouseY);
    m68k_write16(ctx, mw + M68K_WIN_MOUSEX,   (UWORD)w->MouseX);
    m68k_write16(ctx, mw + M68K_WIN_MINWIDTH,  (UWORD)w->MinWidth);
    m68k_write16(ctx, mw + M68K_WIN_MINHEIGHT, (UWORD)w->MinHeight);
    m68k_write16(ctx, mw + M68K_WIN_MAXWIDTH,  w->MaxWidth);
    m68k_write16(ctx, mw + M68K_WIN_MAXHEIGHT, w->MaxHeight);
    m68k_write32(ctx, mw + M68K_WIN_FLAGS,    w->Flags);
    m68k_write32(ctx, mw + M68K_WIN_FLAGS_SYNC, w->Flags);
    m68k_write32(ctx, mw + M68K_WIN_IDCMPFLAGS, w->IDCMPFlags);
    m68k_write16(ctx, mw + M68K_WIN_REQCOUNT, (UWORD)w->ReqCount);
    ctx->mem[mw + M68K_WIN_BORDERLEFT]   = w->BorderLeft;
    ctx->mem[mw + M68K_WIN_BORDERTOP]    = w->BorderTop;
    ctx->mem[mw + M68K_WIN_BORDERRIGHT]  = w->BorderRight;
    ctx->mem[mw + M68K_WIN_BORDERBOTTOM] = w->BorderBottom;
    ctx->mem[mw + M68K_WIN_PTRHEIGHT] = w->PtrHeight;
    ctx->mem[mw + M68K_WIN_PTRWIDTH]  = w->PtrWidth;
    ctx->mem[mw + M68K_WIN_XOFFSET]   = w->XOffset;
    ctx->mem[mw + M68K_WIN_YOFFSET]   = w->YOffset;
    ctx->mem[mw + M68K_WIN_DETAILPEN] = w->DetailPen;
    ctx->mem[mw + M68K_WIN_BLOCKPEN]  = w->BlockPen;
    m68k_write16(ctx, mw + M68K_WIN_GZZMOUSEX, (UWORD)w->GZZMouseX);
    m68k_write16(ctx, mw + M68K_WIN_GZZMOUSEY, (UWORD)w->GZZMouseY);
    m68k_write16(ctx, mw + M68K_WIN_GZZWIDTH,  (UWORD)w->GZZWidth);
    m68k_write16(ctx, mw + M68K_WIN_GZZHEIGHT, (UWORD)w->GZZHeight);
    m68k_write32(ctx, mw + M68K_WIN_MOREFLAGS, w->MoreFlags);

    /* RPort — shadow the Window's RastPort */
    if (w->RPort)
    {
        ULONG mrp = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_RASTPORT, MEMF_CLEAR);
        if (mrp)
        {
            shadow_register(ctx, mrp, w->RPort, 3);
            m68k_write32(ctx, mw + M68K_WIN_RPORT, mrp);
            rp_state_out(ctx, mrp, w->RPort, TRUE);
        }
    }

    /* WLayer (and the RastPort's rp_Layer): programs lock it and read its
       RastPort and bounds; the shadow resolves to the native layer */
    if (w->WLayer)
    {
        ULONG ml = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_LAYER_SHADOW, 0);
        if (ml)
        {
            ULONG mrp = m68k_read32(ctx, mw + M68K_WIN_RPORT);
            memset(ctx->mem + ml, 0, M68K_SIZEOF_LAYER_SHADOW);
            m68k_write32(ctx, ml + M68K_LAYER_RP, mrp);
            m68k_write16(ctx, ml + M68K_LAYER_BOUNDS + 0, (UWORD)w->WLayer->bounds.MinX);
            m68k_write16(ctx, ml + M68K_LAYER_BOUNDS + 2, (UWORD)w->WLayer->bounds.MinY);
            m68k_write16(ctx, ml + M68K_LAYER_BOUNDS + 4, (UWORD)w->WLayer->bounds.MaxX);
            m68k_write16(ctx, ml + M68K_LAYER_BOUNDS + 6, (UWORD)w->WLayer->bounds.MaxY);
            shadow_register(ctx, ml, w->WLayer, M68K_SHADOW_LAYER);
            m68k_write32(ctx, mw + M68K_WIN_WLAYER, ml);
            if (mrp) m68k_write32(ctx, mrp + M68K_RP_LAYER, ml);
        }
    }

    /* UserPort — shadow the MsgPort for WaitPort/GetMsg */
    window_userport_sync(ctx, mw, w);

    /* WScreen: the screen's shadow, made now if the program never asked
       for the screen itself (a window opened on a public screen by name) */
    if (w->WScreen)
    {
        ULONG ms = 0;

        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].native_ptr == (void *)w->WScreen && ctx->shadow_map[i].type == 5)
                { ms = ctx->shadow_map[i].m68k_addr; break; }
        if (!ms)
            ms = shadow_create_by_name(ctx, "Screen", w->WScreen);
        if (ms)
        {
            ULONG mrp = m68k_read32(ctx, mw + M68K_WIN_RPORT);
            m68k_write32(ctx, mw + M68K_WIN_WSCREEN, ms);
            if (mrp)                                          /* window rp_BitMap = the screen's */
                m68k_write32(ctx, mrp + 4, ms + M68K_SCR_BITMAP);
        }
    }

    /* Title */
    if (w->Title)
        m68k_write32(ctx, mw + M68K_WIN_TITLE, host_to_m68k(ctx, (void *)w->Title));

    return mw;
}

/* intuition -606: OpenWindowTagList(A0=newWin, A1=tagList) */
/* A program's window tag list in native form. Every WA_ tag whose value is
   a pointer is translated by type; TAG_MORE/TAG_SKIP are followed. */
static struct TagItem *window_tags_from_m68k(struct M68KEmuContext *ctx, ULONG mt)
{
    struct TagItem *ht;
    int n = 0, max = 128;
    ULONG p = mt, guard = 0;

    if (!mt || !(ht = AllocVec((max + 1) * sizeof(struct TagItem), MEMF_CLEAR)))
        return NULL;
    while (p && n < max && guard++ < 1024)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);
        IPTR d = v;

        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == TAG_IGNORE) { p += 8; continue; }
        switch (tag)
        {
        case WA_Title: case WA_ScreenTitle: case WA_PubScreenName:
            d = v ? (IPTR)m68k_to_host(ctx, v) : 0;
            break;
        case WA_CustomScreen: case WA_PubScreen: case WA_Pointer:
            d = M68KEmu_GuestValue(ctx, v, (IPTR)m68k_to_host_or_shadow(ctx, v));
            break;
        case WA_Gadgets:
            d = v ? (IPTR)gadgets_from_m68k(ctx, v, -1) : 0;
            break;
        case WA_Checkmark: case WA_AmigaKey:
            d = v ? (IPTR)image_from_m68k(ctx, v, 16) : 0;
            break;
        case WA_Zoom:
        {
            /* four WORDs: left, top, width, height */
            static WORD zoom[4];
            int i;
            for (i = 0; i < 4 && v; i++) zoom[i] = (WORD)m68k_read16(ctx, v + i * 2);
            d = v ? (IPTR)zoom : 0;
            break;
        }
        case WA_BackFill:
            /* a 68k hook is not supported yet: it becomes the default
               backfill, so that the last tag of a list still wins */
            d = (IPTR)(v == 1 ? LAYERS_NOBACKFILL : LAYERS_BACKFILL);
            break;
        case WA_ShapeHook:
            /* An explicit NULL opts out of the default window shape. */
            if (v) { p += 8; continue; }
            break;
        case WA_SuperBitMap:
            /* a 68k bitmap: not supported yet, open without it */
            p += 8;
            continue;
        }
        ht[n].ti_Tag = tag;
        ht[n].ti_Data = d;
        n++;
        p += 8;
    }
    ht[n].ti_Tag = TAG_DONE;
    return ht;
}

static IPTR thunk_intuition_OpenWindowTagList(struct M68KEmuContext *ctx, void *cpu)
{
    struct TagItem *ht = window_tags_from_m68k(ctx, THUNK_A(1));
    struct TagItem t[20];
    struct Window *w;

    /* an extended NewWindow: its fields, then the tags, which win */
    if (THUNK_A(0))
    {
        int n = newwindow_tags(ctx, THUNK_A(0), t);
        for (int i = 0; i < n; i++)
            if ((t[i].ti_Tag == WA_Gadgets || t[i].ti_Tag == WA_Checkmark) && ht && FindTagItem(t[i].ti_Tag, ht))
                t[i].ti_Tag = TAG_IGNORE;
        t[n].ti_Tag = ht ? TAG_MORE : TAG_DONE;
        t[n].ti_Data = (IPTR)ht;
        classic_grow(ctx, t);
        w = OpenWindowTagList(NULL, t);
    }
    else
    {
        classic_grow(ctx, ht);
        w = OpenWindowTagList(NULL, ht);
    }
    grow_note(ctx, w);
    if (ht) FreeVec(ht);
    if (ctx->trace_calls)
    {
        struct TagItem *ti = THUNK_A(0) ? t : ht;
        for (int k = 0; ti && k < 64; k++, ti++)
        {
            if (ti->ti_Tag == TAG_DONE) break;
            if (ti->ti_Tag == TAG_MORE) { ti = (struct TagItem *)ti->ti_Data - 1; continue; }
            bug("[m68kemu]   window tag %08lx = %08lx\n", (unsigned long)ti->ti_Tag, (unsigned long)ti->ti_Data);
        }
        bug("[m68kemu] OpenWindowTagList -> %p %dx%d\n", w, w ? w->Width : 0, w ? w->Height : 0);
        if (w)
            bug("[m68kemu]   borders %d %d %d %d, screen WBor %d %d %d %d bar %d font %d\n",
                w->BorderLeft, w->BorderTop, w->BorderRight, w->BorderBottom,
                w->WScreen->WBorLeft, w->WScreen->WBorTop, w->WScreen->WBorRight, w->WScreen->WBorBottom,
                w->WScreen->BarHeight, w->WScreen->Font ? w->WScreen->Font->ta_YSize : -1);
    }
    if (!w) return 0;
    return (IPTR)program_window_shadow(ctx, w);
}

static ULONG idcmp_head(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL take);
static BOOL idcmp_release_window(struct M68KEmuContext *ctx, ULONG mw, struct Window *w, struct MsgPort *port, BOOL closing);

/* intuition -72: CloseWindow(A0=window) */
static IPTR thunk_intuition_CloseWindow(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mw = THUNK_A(0);
    struct Window *w = (struct Window *)shadow_lookup(ctx, mw);
    if (w && m68k_console_close_window(ctx, w) && shadow_lookup(ctx, mw) == w)
    {
        if (!idcmp_release_window(ctx, mw, w, w->UserPort, TRUE))
        {
            m68k_log(ctx, "CloseWindow refused: device reply port still in use");
            return 0;
        }
        strip_detach_window(ctx, w);
        m68k_write32(ctx, mw + M68K_WIN_MENUSTRIP, 0);
        struct Image *check = w->CheckMark;
        struct DrawInfo *dri = GetScreenDrawInfo(w->WScreen);
        if (dri)
        {
            if (check == dri->dri_CheckMark) check = NULL;
            FreeScreenDrawInfo(w->WScreen, dri);
        }
        grow_forget(ctx, w);
        CloseWindow(w);
        requesters_close_window(ctx, mw);
        if (check) image_free(check);
        shadow_destroy(ctx, shadow_find_layout("Window"), mw);
    }
    return 0;
}

/* exec -384: WaitPort(A0=port) — shadow-aware */
static IPTR thunk_exec_WaitPort(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mp = THUNK_A(0);
    m68k_window_flags_in(ctx);
    if (ctx->trace_calls) bug("[m68kemu] WaitPort: m68k_port=0x%lx\n", (unsigned long)mp);
    struct MsgPort *port = (struct MsgPort *)shadow_lookup(ctx, mp);
    if (ctx->trace_calls) bug("[m68kemu] WaitPort: native=%p\n", port);
    if (!port && m68k_port_is_68k(ctx, mp))
        return m68k_port_wait(ctx, mp);
    if (port)
    {
        struct Message *m;
        ULONG linked = idcmp_head(ctx, port, FALSE);
        if (linked) return linked;
        if (port->mp_SigTask == FindTask(NULL) && port->mp_Flags == PA_SIGNAL)
        {
            while (!ctx->faulted && !m68k_task_removed(ctx) && IsListEmpty(&port->mp_MsgList))
                m68k_wait_sigs(ctx, 1UL << port->mp_SigBit);
            if (m68k_task_removed(ctx) || IsListEmpty(&port->mp_MsgList))
                return 0;
            m = (struct Message *)port->mp_MsgList.lh_Head;
        }
        else
        {
            m68k_gil_release(ctx);
            m = WaitPort(port);
            m68k_gil_obtain(ctx);
            if (m68k_task_removed(ctx))
                return 0;
        }
        if (ctx->trace_calls) bug("[m68kemu] WaitPort: woke with %p (sigbit %d task %p)\n", m, port->mp_SigBit, port->mp_SigTask);
        ULONG req = m68k_ioreq_of(ctx, m);
        return req ? (IPTR)req : m ? (IPTR)mp : 0;
    }
    /* No shadow found — m68k code is using a containment-space port, skip */
    return 0;
}

/* exec -372: GetMsg(A0=port) — shadow-aware */
static ULONG imsg_to_m68k(struct M68KEmuContext *ctx, struct IntuiMessage *imsg);
static void gadget_strinfo_sync(struct M68KEmuContext *ctx);
static ULONG notifymsg_to_m68k(struct M68KEmuContext *ctx, struct NotifyMessage *nm);


/* Programs set and clear WFLG_RMBTRAP and WFLG_REPORTMOUSE in Window->Flags
   themselves. Before the program waits, the bits it changed in the shadow
   since the emulator last wrote it go to the native window, bit by bit, as
   Intuition's input handler changes other bits of the same word; then the
   shadow is written from the native window again. */
#define M68K_WIN_PROGRAM_FLAGS (WFLG_RMBTRAP | WFLG_REPORTMOUSE)
void m68k_window_flags_in(struct M68KEmuContext *ctx)
{
    m68k_console_refresh(ctx);
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        struct Window *w = (struct Window *)ctx->shadow_map[i].native_ptr;
        ULONG mw = ctx->shadow_map[i].m68k_addr, mf, last, set, clear;

        if (ctx->shadow_map[i].type != 1 || !w)
            continue;
        mf = m68k_read32(ctx, mw + M68K_WIN_FLAGS);
        last = m68k_read32(ctx, mw + M68K_WIN_FLAGS_SYNC);
        set = mf & ~last & M68K_WIN_PROGRAM_FLAGS;
        clear = last & ~mf & M68K_WIN_PROGRAM_FLAGS;
        if (set)
            AROS_ATOMIC_OR(w->Flags, set);
        if (clear)
            AROS_ATOMIC_AND(w->Flags, ~clear);
        m68k_write32(ctx, mw + M68K_WIN_FLAGS, w->Flags);
        m68k_write32(ctx, mw + M68K_WIN_FLAGS_SYNC, w->Flags);
    }
    /* what the program drew into the planes of a screen on its own BitMap */
    m68k_screen_bitmap_flush(ctx);
}

static IPTR thunk_exec_GetMsg(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mp = THUNK_A(0), mmsg;
    m68k_window_flags_in(ctx);
    struct MsgPort *port = (struct MsgPort *)shadow_lookup(ctx, mp);
    if (!port)
        return m68k_port_is_68k(ctx, mp) ? m68k_port_getmsg(ctx, mp) : 0;

    if ((mmsg = idcmp_head(ctx, port, TRUE)))
    {
        idcmp_collected(ctx, mmsg);
        return mmsg;
    }
    struct IntuiMessage *imsg = (struct IntuiMessage *)GetMsg(port);
    if (!imsg) return 0;
    if ((mmsg = m68k_msg_from_native(ctx, &imsg->ExecMessage)))
        return mmsg;
    if ((mmsg = m68k_ioreq_getmsg(ctx, &imsg->ExecMessage)))
        return mmsg;
    if (ctx->wb_startup && &imsg->ExecMessage == ctx->wb_startup)
        return m68k_wbstartup_in(ctx, &imsg->ExecMessage);
    {
        struct NotifyMessage *nm = (struct NotifyMessage *)imsg;
        if (nm->nm_Class == NOTIFY_CLASS && nm->nm_Code == NOTIFY_CODE)
            return notifymsg_to_m68k(ctx, nm);
    }
    return imsg_to_m68k(ctx, imsg);
}

/* The port a native message is replied to, as the program sees it in
   mn_ReplyPort: one copy per native port, so it does not change from one
   message to the next. Programs test it to tell a message they must reply
   from one they may free. The entry is a MsgPort one, as for other ports
   the program does not own: PutMsg() to it reaches the native port, and
   DeleteMsgPort() leaves it alone. The copy reads as an empty port; the
   native list is not the program's to walk. */
static ULONG imsg_reply_port(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    const struct M68KStructLayout *pl = shadow_find_layout("MsgPort");
    ULONG mp;

    if (!port || !pl)
        return 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == port &&
            ctx->shadow_map[i].type == pl->shadow_type)
            return ctx->shadow_map[i].m68k_addr;
    if ((mp = shadow_create(ctx, pl, port)))
    {
        m68k_write32(ctx, mp + 20, mp + 24);    /* mp_MsgList: lh_Head */
        m68k_write32(ctx, mp + 24, 0);          /* lh_Tail */
        m68k_write32(ctx, mp + 28, mp + 20);    /* lh_TailPred */
    }
    return mp;
}

/* the program's view of a message: IntuiMessage layout, window and gadget
   named by their m68k addresses; ReplyMsg/GT_ReplyIMsg drop it again */
static ULONG imsg_to_m68k(struct M68KEmuContext *ctx, struct IntuiMessage *imsg)
{
    if (ctx->trace_after_msg) ctx->trace_calls = TRUE;
    requester_end_on_gadgetup(ctx, imsg);
    /* Publication leaves the program's gadgets to idcmp_collected(). */
    if (!ctx->publishing) gadget_strinfo_sync(ctx);

    ULONG mi = shadow_create(ctx, shadow_find_layout("IntuiMessage"), imsg);
    if (!mi) return 0;
    m68k_write16(ctx, mi + 18, 52);     /* mn_Length: the size of this copy, not the native one */
    m68k_write32(ctx, mi + 14, imsg_reply_port(ctx, imsg->ExecMessage.mn_ReplyPort));

    /* IDCMPWindow — reverse lookup for the window shadow */
    ULONG m68k_win = 0;
    for (UWORD s = 0; s < ctx->num_shadows; s++)
        if (ctx->shadow_map[s].native_ptr == (void *)imsg->IDCMPWindow && ctx->shadow_map[s].type == 1)
            { m68k_win = ctx->shadow_map[s].m68k_addr; break; }
    m68k_write32(ctx, mi + M68K_IMSG_IDCMPWINDOW, m68k_win);
    /* the generated layout leaves out the fields between IAddress and
       IDCMPWindow: programs hit-test with MouseX/MouseY and tell double
       clicks apart with Seconds/Micros */
    m68k_write16(ctx, mi + 32, (UWORD)imsg->MouseX);
    m68k_write16(ctx, mi + 34, (UWORD)imsg->MouseY);
    m68k_write32(ctx, mi + 36, imsg->Seconds);
    m68k_write32(ctx, mi + 40, imsg->Micros);
    /* programs read the pointer position from the window (Blitz WMouseX/Y) */
    if (m68k_win && imsg->IDCMPWindow)
    {
        m68k_write16(ctx, m68k_win + M68K_WIN_MOUSEY, (UWORD)imsg->IDCMPWindow->MouseY);
        m68k_write16(ctx, m68k_win + M68K_WIN_MOUSEX, (UWORD)imsg->IDCMPWindow->MouseX);
    }
    /* IAddress (offset 28): a gadget message names the program's own gadget */
    {
        ULONG mg = gadget_m68k(ctx, imsg->IAddress);
        if (mg) m68k_write32(ctx, mi + 28, mg);
        if (ctx->num_gadmap && !ctx->publishing) gadgets_sync_back(ctx);
        if ((imsg->Class == IDCMP_MENUPICK || imsg->Class == IDCMP_MENUVERIFY) && ctx->num_menumap)
            menus_sync_back(ctx);
        if (ctx->trace_calls)
            bug("[m68kemu] IntuiMessage class %08lx code %04x iaddr %p -> %08lx\n",
                (unsigned long)imsg->Class, (unsigned)imsg->Code, imsg->IAddress, (unsigned long)mg);
    }
    return (IPTR)mi;
}

/* exec -378: ReplyMsg(A1=message). Only the copies m68kemu made to
   deliver a native message (an IntuiMessage or a NotifyMessage, by the type
   their shadow was registered with) end with the reply: their shadow goes
   and its memory is given back. Any other message with a native twin is
   the program's own (an I/O request from CreateIORequest, which a program
   may reply to itself): it is replied natively and stays, shadow and
   memory, until the program deletes it. */
static IPTR thunk_exec_ReplyMsg(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m_msg = THUNK_A(1);
    const struct M68KStructLayout *nml = shadow_find_layout("NotifyMessage");
    const struct M68KStructLayout *iml = shadow_find_layout("IntuiMessage");
    BOOL notify = FALSE, delivered = FALSE;
    struct Message *msg;

    if (m68k_wbstartup_reply(ctx, m_msg))
        return 0;
    msg = (struct Message *)shadow_lookup(ctx, m_msg);
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m_msg)
        {
            if (nml && ctx->shadow_map[i].type == nml->shadow_type)
                notify = TRUE;
            else if (iml && ctx->shadow_map[i].type == iml->shadow_type)
            {
                idcmp_linked(ctx, i, TRUE);
                delivered = TRUE;
            }
        }
    if (delivered)
        idcmp_collected(ctx, m_msg);
    if (msg) {
        if (ctx->trace_calls) bug("[m68kemu] ReplyMsg %08lx: a native message %p\n", (unsigned long)m_msg, msg);
        if (delivered)
        {
            struct IntuiMessage *imsg = (struct IntuiMessage *)msg;
            if (imsg->Class == IDCMP_MENUVERIFY)
                imsg->Code = m68k_read16(ctx, m_msg + 24);
        }
        ReplyMsg(msg);
        if (notify || delivered)
            shadow_destroy(ctx, notify ? nml : iml, m_msg);
        else if (ctx->trace_calls || ctx->trace_end)
            bug("[m68kemu] ReplyMsg %08lx: the program's own message, replied natively and kept\n", (unsigned long)m_msg);
    }
    else
        m68k_reply(ctx, m_msg);         /* a message the program made */
    return 0;
}

/* exec -366: PutMsg(A0=port, A1=message): a native message the program got
   goes on as it is; one it made travels as described in m68kemu_tasks.c */
static IPTR thunk_exec_PutMsg_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mport = THUNK_A(0), mmsg = THUNK_A(1);
    struct Message *nm;
    struct MsgPort *np;

    if (m68k_fh_putmsg(ctx, mport, mmsg))
        return 0;
    nm = (struct Message *)shadow_lookup(ctx, mmsg);
    np = (struct MsgPort *)shadow_lookup(ctx, mport);
    if (nm && np)
        PutMsg(np, nm);
    else if (!nm)
        m68k_deliver(ctx, mport, mmsg, NT_MESSAGE);
    return 0;
}

/* exec -318: Wait(D0=signalSet): the program's other tasks run meanwhile */
static IPTR thunk_exec_Wait_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG sigs = THUNK_D(0);

    m68k_window_flags_in(ctx);
    const ULONG received = m68k_wait_sigs(ctx, sigs);
    m68k_console_refresh(ctx);
    return received;
}

/* ── DOS notification: the request the handler sees is a native copy ──
   m68k NotifyRequest: nr_Name 0, nr_FullName 4, nr_UserData 8,
   nr_Flags 12, nr_Port / nr_Task 16, nr_SignalNum 20 */
static ULONG notifymsg_to_m68k(struct M68KEmuContext *ctx, struct NotifyMessage *nm)
{
    ULONG mm = shadow_create(ctx, shadow_find_layout("NotifyMessage"), nm), mnr = 0;

    if (!mm)
    {
        ReplyMsg(&nm->nm_ExecMessage);
        return 0;
    }
    for (UWORD i = 0; i < ctx->num_notify; i++)
        if (ctx->notify[i].nr == nm->nm_NReq)
            mnr = ctx->notify[i].m68k;
    m68k_write16(ctx, mm + 18, 38);     /* mn_Length: the size of this copy */
    m68k_write32(ctx, mm + 20, nm->nm_Class);
    m68k_write16(ctx, mm + 24, nm->nm_Code);
    m68k_write32(ctx, mm + 26, mnr);
    return mm;
}

static char *m68k_strdup_native(struct M68KEmuContext *ctx, ULONG s)
{
    ULONG len;
    char *d;

    if (!s || s >= ctx->mem_size)
        return NULL;
    len = strnlen((const char *)ctx->mem + s, ctx->mem_size - s);
    if ((d = AllocVec(len + 1, MEMF_ANY)))
    {
        memcpy(d, ctx->mem + s, len);
        d[len] = 0;
    }
    return d;
}

/* dos -888: StartNotify(D1=notify) */
static IPTR thunk_dos_StartNotify_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_D(1), flags, fn;
    struct NotifyRequest *nr;

    if (!m68k_in_mem(ctx, m, 48) || ctx->num_notify >= sizeof(ctx->notify) / sizeof(ctx->notify[0]))
        return DOSFALSE;
    if (!(nr = AllocVec(sizeof(*nr), MEMF_CLEAR)))
        return DOSFALSE;
    flags = m68k_read32(ctx, m + 12);
    nr->nr_Name = (STRPTR)m68k_strdup_native(ctx, m68k_read32(ctx, m));
    nr->nr_UserData = m;
    nr->nr_Flags = flags & ~NRF_MAGIC;
    if (flags & NRF_SEND_MESSAGE)
        nr->nr_stuff.nr_Msg.nr_Port = (struct MsgPort *)shadow_lookup(ctx, m68k_read32(ctx, m + 16));
    else if (flags & NRF_SEND_SIGNAL)
    {
        nr->nr_stuff.nr_Signal.nr_Task = FindTask(NULL);
        nr->nr_stuff.nr_Signal.nr_SignalNum = ctx->mem[m + 20];
    }
    if (!nr->nr_Name || ((flags & NRF_SEND_MESSAGE) && !nr->nr_stuff.nr_Msg.nr_Port) || !StartNotify(nr))
    {
        FreeVec(nr->nr_Name);
        FreeVec(nr);
        return DOSFALSE;
    }
    fn = 0;
    if (nr->nr_FullName)
    {
        ULONG len = strlen((const char *)nr->nr_FullName);
        if ((fn = M68KEmu_HeapAlloc(ctx, len + 1, 0)))
            memcpy(ctx->mem + fn, nr->nr_FullName, len + 1);
    }
    m68k_write32(ctx, m + 4, fn);
    ctx->notify[ctx->num_notify].m68k = m;
    ctx->notify[ctx->num_notify].nr = nr;
    ctx->num_notify++;
    return DOSTRUE;
}

/* dos -894: EndNotify(D1=notify) */
static IPTR thunk_dos_EndNotify_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_D(1);

    for (UWORD i = 0; i < ctx->num_notify; i++)
        if (ctx->notify[i].m68k == m)
        {
            struct NotifyRequest *nr = ctx->notify[i].nr;
            ULONG fn = m68k_read32(ctx, m + 4);

            EndNotify(nr);
            FreeVec(nr->nr_Name);
            FreeVec(nr);
            if (fn && fn < ctx->mem_size)
            {
                M68KEmu_HeapFree(ctx, fn, strlen((const char *)ctx->mem + fn) + 1);
                m68k_write32(ctx, m + 4, 0);
            }
            ctx->notify[i] = ctx->notify[--ctx->num_notify];
            break;
        }
    return 0;
}


/* exec -732: StackSwap(A0=struct StackSwapStruct *) — exchange the program's
   stack pointer with stk_Pointer; the second call swaps back. The return
   address is already popped here, so A7 is the caller's stack pointer. */
static IPTR thunk_exec_StackSwap(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG sss = THUNK_A(0);
    ULONG newsp, sp, proc;
    struct M68KTaskState *ts;

    if (!sss || !m68k_in_mem(ctx, sss, 12))
        return 0;
    sp = THUNK_A(7);
    newsp = m68k_read32(ctx, sss + 8);
    m68k_write32(ctx, sss + 8, sp);
    /* exec exchanges the bounds too: stk_Lower/stk_Upper with the task's
       tc_SPLower/tc_SPUpper, so the second call puts both back. Obtain the
       old bounds before changing A7 or publishing the new stack. */
    ts = m68k_ts(ctx);
    if (ts != &ctx->orphan && (proc = m68k_process_of(ctx, FindTask(NULL))))
    {
        ULONG lower = m68k_read32(ctx, sss), upper = m68k_read32(ctx, sss + 4);

        m68k_write32(ctx, sss, m68k_read32(ctx, proc + M68K_TC_SPLOWER));
        m68k_write32(ctx, sss + 4, m68k_read32(ctx, proc + M68K_TC_SPUPPER));
        ts->stk_lower = lower;
        ts->stk_upper = upper;
        m68k_write32(ctx, proc + M68K_TC_SPLOWER, lower);
        m68k_write32(ctx, proc + M68K_TC_SPUPPER, upper);
        m68k_write32(ctx, proc + M68K_TC_SPREG, newsp);
    }
    THUNK_SET_A(7, newsp);
    return 0;
}

/* exec -150: SuperState() / -156: UserState(D0=sysStack). The program
   already runs in supervisor mode on its own stack (from reset), so there
   is no mode to change: SuperState answers with the current stack pointer
   for the matching UserState, which has nothing to restore. */
static IPTR thunk_exec_SuperState(struct M68KEmuContext *ctx, void *cpu)
{
    return THUNK_A(7);
}

static IPTR thunk_exec_UserState(struct M68KEmuContext *ctx, void *cpu)
{
    return 0;
}

/* exec -306: SetSignal(D0=newSignals, D1=signalSet) -> D0=oldSignals */
static IPTR thunk_exec_SetSignal(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mask = ~(ULONG)SIGF_M68KEMU;

    return (IPTR)(SetSignal(THUNK_D(0) & mask, THUNK_D(1) & mask) & mask);
}

/* exec -324: Signal(A1=task, D0=signalSet) */
static IPTR thunk_exec_Signal(struct M68KEmuContext *ctx, void *cpu)
{
    struct Task *task = m68k_native_task(ctx, THUNK_A(1));

    if (task)
        Signal(task, THUNK_D(0) & ~SIGF_M68KEMU);
    return 0;
}

/* Exec lists in the program's memory have 32-bit big-endian links: the
   native list functions would write native pointers into them. A list
   that is a shadow of a native one is left to the native functions; the
   nodes go with their list (a program's nodes may be shadows too). */
#define ML_NATIVE(a) ((a) == 0 || (a) >= ctx->mem_size || shadow_lookup(ctx, (a)))

static void ml_addhead(struct M68KEmuContext *ctx, ULONG l, ULONG n)
{
    ULONG head = m68k_read32(ctx, l);
    m68k_write32(ctx, n, head);
    m68k_write32(ctx, n + 4, l);
    m68k_write32(ctx, head + 4, n);
    m68k_write32(ctx, l, n);
}

static void ml_addtail(struct M68KEmuContext *ctx, ULONG l, ULONG n)
{
    ULONG tailpred = m68k_read32(ctx, l + 8);
    m68k_write32(ctx, n, l + 4);
    m68k_write32(ctx, n + 4, tailpred);
    m68k_write32(ctx, tailpred, n);
    m68k_write32(ctx, l + 8, n);
}

static void ml_remove(struct M68KEmuContext *ctx, ULONG n)
{
    ULONG succ = m68k_read32(ctx, n), pred = m68k_read32(ctx, n + 4);
    m68k_write32(ctx, pred, succ);
    m68k_write32(ctx, succ + 4, pred);
}

/* exec -828: NewMinList(A0=list) */
static IPTR thunk_exec_NewMinList_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG l = THUNK_A(0);

    if (ML_NATIVE(l))
    {
        if (l)
            NewMinList(THUNK_PTR(0));
        return 0;
    }
    if (!m68k_in_mem(ctx, l, 12))
        return 0;
    m68k_write32(ctx, l + 0, l + 4);            /* mlh_Head */
    m68k_write32(ctx, l + 4, 0);                /* mlh_Tail */
    m68k_write32(ctx, l + 8, l);                /* mlh_TailPred */
    return 0;
}

/* exec -234: Insert(A0=list, A1=node, A2=pred) */
static IPTR thunk_exec_Insert_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG l = THUNK_A(0), n = THUNK_A(1), pred = THUNK_A(2);
    if (ML_NATIVE(l))
    {
        Insert(THUNK_PTR(0), THUNK_PTR(1), THUNK_PTR(2));
        return 0;
    }
    if (!pred)
        ml_addhead(ctx, l, n);
    else if (m68k_read32(ctx, pred))
    {
        ULONG succ = m68k_read32(ctx, pred);
        m68k_write32(ctx, n, succ);
        m68k_write32(ctx, n + 4, pred);
        m68k_write32(ctx, succ + 4, n);
        m68k_write32(ctx, pred, n);
    }
    else
    {
        /* pred is the list's tail node */
        ULONG before = m68k_read32(ctx, pred + 4);
        m68k_write32(ctx, n, pred);
        m68k_write32(ctx, n + 4, before);
        m68k_write32(ctx, before, n);
        m68k_write32(ctx, pred + 4, n);
    }
    return 0;
}

/* exec -240: AddHead(A0=list, A1=node) */
static IPTR thunk_exec_AddHead_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (ML_NATIVE(THUNK_A(0)))
        AddHead(THUNK_PTR(0), THUNK_PTR(1));
    else
        ml_addhead(ctx, THUNK_A(0), THUNK_A(1));
    return 0;
}

/* exec -246: AddTail(A0=list, A1=node) */
static IPTR thunk_exec_AddTail_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (ML_NATIVE(THUNK_A(0)))
        AddTail(THUNK_PTR(0), THUNK_PTR(1));
    else
        ml_addtail(ctx, THUNK_A(0), THUNK_A(1));
    return 0;
}

/* A link slot of len bytes at a in the program's memory: not 0, even, wholly
   inside and writable by the thunks. */
static BOOL ml_slot_ok(struct M68KEmuContext *ctx, ULONG a, ULONG len)
{
    return a && !(a & 1) && a < ctx->mem_size && ctx->mem_size - a >= len && m68k_write_allowed(ctx, a);
}

/* TRUE when node n is linked into a list in the program's memory as the
   m68k list functions link it: n, its successor's ln_Pred slot and its
   predecessor's ln_Succ slot are all there, and both neighbours point back
   at n (the list sentinels lh_Tail and lh_Head pass as such neighbours).
   Only those functions write such links: when a native structure is copied
   into its shadow its native ln_Succ and ln_Pred become 0. Nothing is
   written here. */
static BOOL ml_guest_linked(struct M68KEmuContext *ctx, ULONG n)
{
    ULONG succ, pred;

    if (!ml_slot_ok(ctx, n, 8))
        return FALSE;
    succ = m68k_read32(ctx, n);
    pred = m68k_read32(ctx, n + 4);
    if (succ == n || pred == n || !ml_slot_ok(ctx, succ, 8) || !ml_slot_ok(ctx, succ + 4, 4) || !ml_slot_ok(ctx, pred, 4))
        return FALSE;
    return m68k_read32(ctx, pred) == n && m68k_read32(ctx, succ + 4) == n;
}

/* exec -252: Remove(A1=node). Remove has no list argument, so the node's
   own links say which list it is on. A node the program linked into a list
   in its memory (Insert, AddHead, AddTail and Enqueue take the m68k path for
   such a list, whatever the node) is unlinked there, even when it has a
   native twin, such as an I/O request from CreateIORequest: the twin's
   links are not the ones the program wrote. A node with a native twin and
   no such links is removed natively, as before, if the twin has both links:
   exec's Remove writes through them, and a twin that was never put on a
   native list (CreateIORequest clears it) has none. A node only in the
   program's memory without valid links is left as it is. */
static IPTR thunk_exec_Remove_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG n = THUNK_A(1);

    if (n && n < ctx->mem_size && ml_guest_linked(ctx, n))
    {
        if ((ctx->trace_calls || ctx->trace_end) && shadow_lookup(ctx, n))
            bug("[m68kemu] Remove %08lx: a node with a native twin, linked in the program's list, unlinked there\n", (unsigned long)n);
        ml_remove(ctx, n);
    }
    else if (ML_NATIVE(n))
    {
        struct Node *nn = (struct Node *)THUNK_PTR(1);

        if (nn && nn->ln_Succ && nn->ln_Pred)
            Remove(nn);
        else if (ctx->trace_calls || ctx->trace_end)
            bug("[m68kemu] Remove %08lx: the native node %p is on no list, left as it is\n", (unsigned long)n, nn);
    }
    else if (ctx->trace_calls || ctx->trace_end)
        bug("[m68kemu] Remove %08lx: no valid links in the program's memory, left as it is\n", (unsigned long)n);
    return 0;
}

/* exec -258: RemHead(A0=list) -> D0=node */
static IPTR thunk_exec_RemHead_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG l = THUNK_A(0), head;
    if (ML_NATIVE(l))
        return m68k_native_out(ctx, RemHead(THUNK_PTR(0)));
    head = m68k_read32(ctx, l);
    if (!m68k_read32(ctx, head))
        return 0;
    ml_remove(ctx, head);
    return head;
}

/* exec -264: RemTail(A0=list) -> D0=node */
static IPTR thunk_exec_RemTail_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG l = THUNK_A(0), tail;
    if (ML_NATIVE(l))
        return m68k_native_out(ctx, RemTail(THUNK_PTR(0)));
    tail = m68k_read32(ctx, l + 8);
    if (!m68k_read32(ctx, tail + 4))
        return 0;
    ml_remove(ctx, tail);
    return tail;
}

/* exec -270: Enqueue(A0=list, A1=node): by ln_Pri, after equal priorities */
static IPTR thunk_exec_Enqueue_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG l = THUNK_A(0), n = THUNK_A(1), next, pred;
    BYTE pri;
    int guard = 0;
    if (ML_NATIVE(l))
    {
        Enqueue(THUNK_PTR(0), THUNK_PTR(1));
        return 0;
    }
    pri = (BYTE)ctx->mem[n + 9];
    for (next = m68k_read32(ctx, l); m68k_read32(ctx, next) && guard++ < 1000000; next = m68k_read32(ctx, next))
        if ((BYTE)ctx->mem[next + 9] < pri)
            break;
    pred = m68k_read32(ctx, next + 4);
    m68k_write32(ctx, n, next);
    m68k_write32(ctx, n + 4, pred);
    m68k_write32(ctx, pred, n);
    m68k_write32(ctx, next + 4, n);
    return 0;
}

/* exec -276: FindName(A0=list, A1=name) -> D0=node */
static IPTR thunk_exec_FindName(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m68k_list = THUNK_A(0);
    struct List *list;
    CONST_STRPTR name;
    struct Node *node;

    if (m68k_list == ctx->m68k_sysbase + M68K_EXECBASE_LIBLIST)
    {
        ULONG query_addr = THUNK_A(1);
        const char *query = m68k_to_host(ctx, query_addr);
        const char *end;
        ULONG len;

        if (!query || !(end = memchr(query, 0, ctx->mem_size - query_addr)))
            return 0;
        len = (ULONG)(end - query) + 1;

        /* Registered 68k libraries are kept off the projected LibList.
           FindName matches the live ln_Name, including its terminator.
           The recorded basename is the key for OpenLibrary's reopen path. */
        for (UWORD i = 0; i < ctx->num_m68klibs; i++)
        {
            ULONG base = ctx->m68klibs[i].base;
            ULONG node_name = m68k_read32(ctx, base + M68K_LIB_LNNAME);

            if (m68k_in_mem(ctx, node_name, len) &&
                memcmp(ctx->mem + node_name, query, len) == 0)
                return base;
        }
        /* Preserve the fallback for libraries provided by the bridge. */
        return (IPTR)M68KEmu_OpenLibrary(ctx, query);
    }
    /* The bridge has no registry of guest devices or resources. */
    if (m68k_list == ctx->m68k_sysbase + M68K_EXECBASE_DEVICELIST ||
        m68k_list == ctx->m68k_sysbase + M68K_EXECBASE_RESOURCELIST)
        return 0;
    /* PortList and SemaphoreList are empty in the fake ExecBase as well:
       exec guards the native lists with locks the program does not take,
       so a name is looked up through the calls that take them, which look
       at the program's own ports and semaphores first */
    if (m68k_list == ctx->m68k_sysbase + M68K_EXECBASE_PORTLIST)
        return thunk_exec_FindPort(ctx, cpu);
    if (m68k_list == ctx->m68k_sysbase + M68K_EXECBASE_SEMAPHORELIST)
        return thunk_exec_FindSemaphore(ctx, cpu);

    if (!ML_NATIVE(m68k_list))
    {
        /* a list in the program's memory; A0 may also be a node to start after */
        ULONG n;
        int guard = 0;
        name = (CONST_STRPTR)m68k_to_host(ctx, THUNK_A(1));
        if (!name) return 0;
        for (n = m68k_read32(ctx, m68k_list); n && m68k_read32(ctx, n) && guard++ < 1000000; n = m68k_read32(ctx, n))
        {
            CONST_STRPTR nn = (CONST_STRPTR)m68k_to_host(ctx, m68k_read32(ctx, n + 10));
            if (nn && strcmp((const char *)nn, (const char *)name) == 0)
                return n;
        }
        return 0;
    }

    list = (struct List *)THUNK_PTR(0);
    name = (CONST_STRPTR)THUNK_PTR(1);
    if (!list || !name) return 0;
    node = FindName(list, name);
    if (!node) return 0;
    /* For libraries/devices, return our fake base if we have one,
       otherwise return 0 — a shadow struct would crash if used as a base */
    if (node->ln_Type == NT_LIBRARY || node->ln_Type == NT_DEVICE)
    {
        ULONG base = M68KEmu_FindLibBase(ctx, name);
        return base ? (IPTR)base : 0;
    }
    return shadow_create_by_name(ctx, "Node", node);
}
/* These calls would switch to a native stack or launch a native task
   with the program's PCs and TASKTAG_PRELAUNCHHOOK. */
static IPTR thunk_exec_NewStackSwap_m(struct M68KEmuContext *ctx, void *cpu) { (void)ctx; (void)cpu; return 0; }
static IPTR thunk_exec_NewCreateTaskA_m(struct M68KEmuContext *ctx, void *cpu) { (void)ctx; (void)cpu; return 0; }
static IPTR thunk_exec_NewAddTask_m(struct M68KEmuContext *ctx, void *cpu) { (void)ctx; (void)cpu; return 0; }

/* AVL Tree stubs */
static IPTR thunk_exec_AVL_AddNode(struct M68KEmuContext *ctx, void *cpu) { return 0; }
static IPTR thunk_exec_AVL_RemNodeByAddress(struct M68KEmuContext *ctx, void *cpu) { return 0; }
static IPTR thunk_exec_AVL_RemNodeByKey(struct M68KEmuContext *ctx, void *cpu) { (void)ctx; (void)cpu; return 0; }
static IPTR thunk_exec_AVL_FindNode(struct M68KEmuContext *ctx, void *cpu) { return 0; }
static IPTR thunk_exec_AVL_FindPrevNodeByKey(struct M68KEmuContext *ctx, void *cpu) { (void)ctx; (void)cpu; return 0; }
static IPTR thunk_exec_AVL_FindNextNodeByKey(struct M68KEmuContext *ctx, void *cpu) { (void)ctx; (void)cpu; return 0; }


/* exec -30: Supervisor(A5=userFunc) -> D0
   The user function runs in supervisor mode and typically does:
     MOVE.W SR,D0
     RTE
   We redirect execution to the user function after the LINEA/RTE return.
   willExecute detects sv_redirect and adjusts the exception frame target. */
static IPTR thunk_exec_Supervisor(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG userFunc = THUNK_A(5);
    if (ctx->trace_calls) bug("[m68kemu] Supervisor: userFunc=0x%lx\n", (unsigned long)userFunc);
    m68k_ts(ctx)->sv_redirect = userFunc;
    return 0; /* D0 will be set by the user function */
}



IPTR m68k_OpenDevice(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_CloseDevice(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_DoIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_SendIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_CheckIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_WaitIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_AbortIO(struct M68KEmuContext *ctx, void *cpu);

const struct M68KThunkEntry m68kemu_thunks_exec[] = {
    { 234, thunk_exec_Insert_m },
    { 240, thunk_exec_AddHead_m },
    { 246, thunk_exec_AddTail_m },
    { 252, thunk_exec_Remove_m },
    { 258, thunk_exec_RemHead_m },
    { 264, thunk_exec_RemTail_m },
    { 270, thunk_exec_Enqueue_m },
    { 444, m68k_OpenDevice },
    { 450, m68k_CloseDevice },
    { 456, m68k_DoIO },
    { 462, m68k_SendIO },
    { 468, m68k_CheckIO },
    { 474, m68k_WaitIO },
    { 480, m68k_AbortIO },
    { 732, thunk_exec_StackSwap },
    { 150, thunk_exec_SuperState },
    { 156, thunk_exec_UserState },
    { 30, thunk_exec_Supervisor },
    { 804, thunk_exec_NewStackSwap_m },
    { 918, thunk_exec_NewCreateTaskA_m },
    { 1056, thunk_exec_NewAddTask_m },
    { 852, thunk_exec_AVL_AddNode },
    { 858, thunk_exec_AVL_RemNodeByAddress },
    { 864, thunk_exec_AVL_RemNodeByKey },
    { 870, thunk_exec_AVL_FindNode },
    { 882, thunk_exec_AVL_FindPrevNodeByKey },
    { 894, thunk_exec_AVL_FindNextNodeByKey },
    { 552, thunk_exec_OpenLibrary },
    { 408, thunk_exec_OldOpenLibrary },
    { 498, thunk_exec_OpenResource },
    { 180, thunk_exec_Cause },
    { 162, thunk_exec_SetIntVector },
    { 168, thunk_exec_AddIntServer },
    { 174, thunk_exec_RemIntServer },
    { 414, thunk_exec_CloseLibrary },
    { 198, thunk_exec_AllocMem },
    { 210, thunk_exec_FreeMem },
    {  78, thunk_exec_InitStruct },
    {  84, thunk_exec_MakeLibrary },
    {  90, thunk_exec_MakeFunctions },
    { 396, thunk_exec_AddLibrary },
    { 294, thunk_exec_FindTask },
    { 996, thunk_exec_FindTaskByPID_m },
    { 132, thunk_exec_Forbid },
    { 120, thunk_exec_Disable_m },
    { 126, thunk_exec_Enable_m },
    { 138, thunk_exec_Permit },
    { 624, thunk_exec_CopyMem },
    { 636, thunk_exec_CacheClearU },
    { 534, thunk_exec_TypeOfMem },
    { 696, thunk_exec_CreatePool },
    { 708, thunk_exec_AllocPooled },
    { 714, thunk_exec_FreePooled },
    { 702, thunk_exec_DeletePool },
    { 684, thunk_exec_AllocVec },
    { 690, thunk_exec_FreeVec },
    { 216, thunk_exec_AvailMem },
    { 186, thunk_exec_Allocate_m },
    { 222, thunk_exec_AllocEntry_m },
    { 228, thunk_exec_FreeEntry_m },
    { 648, thunk_exec_CacheControl_m },
    { 204, thunk_exec_AllocAbs_m },
    { 192, thunk_exec_Deallocate_m },
    { 384, thunk_exec_WaitPort },
    { 366, thunk_exec_PutMsg_m },
    { 318, thunk_exec_Wait_m },
    { 372, thunk_exec_GetMsg },
    { 378, thunk_exec_ReplyMsg },
    { 306, thunk_exec_SetSignal },
    { 324, thunk_exec_Signal },
    { 276, thunk_exec_FindName },
    { 522, thunk_exec_RawDoFmt },
    { 558, thunk_exec_InitSemaphore },
    { 564, thunk_exec_ObtainSemaphore },
    { 570, thunk_exec_ReleaseSemaphore },
    { 576, thunk_exec_AttemptSemaphore },
    { 582, thunk_exec_ObtainSemaphoreList },
    { 588, thunk_exec_ReleaseSemaphoreList },
    { 594, thunk_exec_FindSemaphore },
    { 600, thunk_exec_AddSemaphore },
    { 606, thunk_exec_RemSemaphore },
    { 678, thunk_exec_ObtainSemaphoreShared },
    { 720, thunk_exec_AttemptSemaphoreShared },
    { 354, thunk_exec_AddPort },
    { 360, thunk_exec_RemPort },
    { 390, thunk_exec_FindPort },
    { 420, thunk_exec_SetFunction },
    { 630, thunk_exec_CopyMem },
    { 654, thunk_exec_CreateIORequest_m },
    { 660, thunk_exec_DeleteIORequest_m },
    { 282, thunk_exec_AddTask_m },
    { 288, thunk_exec_RemTask_m },
    { 300, thunk_exec_SetTaskPri_m },
    { 342, thunk_exec_AllocTrap_m },
    { 348, thunk_exec_FreeTrap_m },
    { 828, thunk_exec_NewMinList_m },
    { 0, NULL }
};
const ULONG m68kemu_thunks_exec_count = sizeof(m68kemu_thunks_exec) / sizeof(m68kemu_thunks_exec[0]);

static BOOL idcmp_verify(struct IntuiMessage *im)
{
    return im->Class == IDCMP_MENUVERIFY || im->Class == IDCMP_SIZEVERIFY || im->Class == IDCMP_REQVERIFY;
}

/* Take only an ordinary head. For teardown, collect
   this window's messages in order in one pass, leaving other traffic
   in place. Only the detached nodes use ln_Succ as a private chain. */
static struct IntuiMessage *idcmp_take(struct MsgPort *port, struct Window *w, BOOL strip)
{
    struct List *list = &port->mp_MsgList;
    struct Node *first = NULL, **tail = &first;
    struct Node *pred = (struct Node *)&list->lh_Head;
    if (!w->WindowPort) return NULL;
#if defined(__AROSEXEC_SMP__)
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    (void)KernelBase;
#endif
    Disable();
#if defined(__AROSEXEC_SMP__)
    KrnSpinLock(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
#endif
    for (struct Node *n = list->lh_Head, *next; n && n != (struct Node *)&list->lh_Tail; n = next)
    {
        struct Message *msg = (struct Message *)n;
        next = n->ln_Succ;
        /* A cycle cannot have reciprocal links all the way from the head. */
        if (n->ln_Pred != pred || !next || next->ln_Pred != n) break;
        if (n->ln_Type == NT_MESSAGE && msg->mn_ReplyPort == w->WindowPort &&
            msg->mn_Length >= sizeof(struct IntuiMessage) && ((struct IntuiMessage *)msg)->IDCMPWindow == w)
        {
            if (!strip && idcmp_verify((struct IntuiMessage *)msg)) break;
            Remove(n);
            n->ln_Succ = n->ln_Pred = NULL;
            *tail = n;
            tail = &n->ln_Succ;
        }
        else
            pred = n;
        if (!strip) break;
    }
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&port->mp_SpinLock);
#endif
    Enable();
    return (struct IntuiMessage *)first;
}

static void idcmp_restore(struct MsgPort *port, struct IntuiMessage *im)
{
#if defined(__AROSEXEC_SMP__)
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    (void)KernelBase;
#endif
    Disable();
#if defined(__AROSEXEC_SMP__)
    KrnSpinLock(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
#endif
    AddHead(&port->mp_MsgList, &im->ExecMessage.mn_Node);
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&port->mp_SpinLock);
#endif
    Enable();
}

static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take)
{
    ULONG mp = ctx->shadow_map[slot].idcmp_port;
    ULONG mi = ctx->shadow_map[slot].m68k_addr;
    if (!mp) return FALSE;
    /* A program node can precede the copy. Follow reciprocal links back
       to this port, so a copy moved to a different list stays there. */
    ULONG n = mi;
    while (n != mp + 20 && ml_guest_linked(ctx, n))
    {
        n = m68k_read32(ctx, n + 4);
        if (n == mi) break;
    }
    BOOL linked = n == mp + 20;
    if (!linked || take)
        ctx->shadow_map[slot].idcmp_port = 0;
    if (linked && take)
    {
        ml_remove(ctx, mi);
        m68k_write32(ctx, mi, 0);
        m68k_write32(ctx, mi + 4, 0);
    }
    return linked;
}

/* Publication left the end of a requester and the state Intuition wrote
   to gadgets for this point: the program has the message now, and after
   its reply may free what the message names. Entries can move. */
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mi && ctx->shadow_map[i].idcmp_owed)
        {
            ctx->shadow_map[i].idcmp_owed = FALSE;
            requester_end_on_gadgetup(ctx, ctx->shadow_map[i].native_ptr);
            gadget_strinfo_sync(ctx);
            if (ctx->num_gadmap) gadgets_sync_back(ctx);
            return;
        }
}

static ULONG idcmp_head(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL take)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].idcmp_port && shadow_lookup(ctx, ctx->shadow_map[i].idcmp_port) == port &&
            idcmp_linked(ctx, i, take))
            return ctx->shadow_map[i].m68k_addr;
    return 0;
}

/* The program may have written another address to UserPort. Only the
   native port tells whose it is. */
static BOOL idcmp_program_port(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    if (m68k_port_is_twin(ctx, port))
        return TRUE;
    for (UWORD i = 0; i < ctx->num_owned_ports; i++)
        if (ctx->owned_ports[i] == port)
            return TRUE;
    return FALSE;
}

/* Run only on return to a program task, with its lock held. No signal
   manipulation: the native PutMsg has already signalled this task. */
static void idcmp_publish(struct M68KEmuContext *ctx)
{
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts;
    if (ctx->faulted || ctx->forbid || ctx->disable ||
        __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) != me ||
        !(ts = m68k_ts_find(ctx, me)) || ts->cause_depth || m68k_task_removed(ctx) ||
        m68k_chipset_irq_active_for(&ctx->chipset, me))
        return;

    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        if (!ctx->shadow_map[i].program_window || ctx->shadow_map[i].saved_addr_only)
            continue;
        struct Window *w = ctx->shadow_map[i].native_ptr;
        struct MsgPort *port = w->UserPort;
        if (!port || IsListEmpty(&port->mp_MsgList)) continue;
        ULONG mw = ctx->shadow_map[i].m68k_addr;
        ULONG mp = m68k_read32(ctx, mw + M68K_WIN_USERPORT);
        ULONG list = mp + 20;
        if (!ml_slot_ok(ctx, mp, M68K_SIZEOF_MSGPORT) || (ctx->low_guard && mp < 0x400) ||
            m68k_read32(ctx, list) != list + 4 || m68k_read32(ctx, list + 4) ||
            m68k_read32(ctx, list + 8) != list)
            continue;
        /* A class may share a program port. Leave the entire queue to
           its native reader while any such window is attached. */
        BOOL copied = FALSE, native_reader = FALSE;
        for (UWORD j = 0; j < ctx->num_shadows; j++)
        {
            if (ctx->shadow_map[j].saved_addr_only) continue;
            if (ctx->shadow_map[j].type == 4 && ctx->shadow_map[j].m68k_addr == mp)
                copied = TRUE;
            if (ctx->shadow_map[j].type == M68K_SHADOW_WINDOW && !ctx->shadow_map[j].program_window &&
                ctx->shadow_map[j].native_ptr && ctx->shadow_map[j].native_ptr != w &&
                ((struct Window *)ctx->shadow_map[j].native_ptr)->UserPort == port)
                native_reader = TRUE;
        }
        if (native_reader || shadow_lookup(ctx, mp) != port || (!copied && !idcmp_program_port(ctx, port)) ||
            port->mp_Flags != PA_SIGNAL || port->mp_SigTask != me || idcmp_head(ctx, port, FALSE))
            continue;

        struct IntuiMessage *im = idcmp_take(port, w, FALSE);
        if (!im) continue;
        /* The message has to name its reply port. A full table can still
           hold the message copy after refusing the port. */
        const UWORD shadows = ctx->num_shadows;
        const ULONG reply = imsg_reply_port(ctx, im->ExecMessage.mn_ReplyPort);
        ULONG mi = 0;
        if (reply)
        {
            ctx->publishing = im;
            mi = imsg_to_m68k(ctx, im);
            ctx->publishing = NULL;
        }
        if (!mi)
        {
            /* Give back the entry a new reply port took. GetMsg needs it
               to convert the message, which it has taken by then. */
            if (reply && ctx->num_shadows > shadows)
                shadow_destroy(ctx, shadow_find_layout("MsgPort"), reply);
            idcmp_restore(port, im);
            continue;
        }
        for (UWORD j = 0; j < ctx->num_shadows; j++)
            if (ctx->shadow_map[j].m68k_addr == mi)
            {
                ctx->shadow_map[j].idcmp_port = mp;
                ctx->shadow_map[j].idcmp_owed = TRUE;
                break;
            }
        /* A stale class entry may name the same native address. */
        m68k_write32(ctx, mi + M68K_IMSG_IDCMPWINDOW, mw);
        ctx->mem[mi + 8] = NT_MESSAGE;
        ml_addtail(ctx, list, mi);
    }
}

/* Return the head for GadTools or reply before deleting its port. A
   head that goes back is collected by its next conversion: a requester
   retired here would leave the message naming a freed gadget. */
static BOOL idcmp_retire(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL restore)
{
    ULONG mi = idcmp_head(ctx, port, TRUE);
    struct IntuiMessage *im = mi ? shadow_lookup(ctx, mi) : NULL;
    if (!im) return FALSE;
    if (!restore) idcmp_collected(ctx, mi);
    shadow_destroy(ctx, shadow_find_layout("IntuiMessage"), mi);
    if (restore)
        idcmp_restore(port, im);
    else
        ReplyMsg(&im->ExecMessage);
    return TRUE;
}

/* The program may have changed UserPort since publication. Return only
   the current private port's head to Intuition for its close drain. */
static void idcmp_retire_window(struct M68KEmuContext *ctx, struct Window *w, struct MsgPort *drain)
{
    UWORD i = 0;
    while (i < ctx->num_shadows)
    {
        ULONG mp = ctx->shadow_map[i].idcmp_port;
        struct IntuiMessage *im = ctx->shadow_map[i].native_ptr;
        if (!mp || im->IDCMPWindow != w || !idcmp_linked(ctx, i, TRUE))
        {
            i++;
            continue;
        }
        ULONG mi = ctx->shadow_map[i].m68k_addr;
        shadow_destroy(ctx, shadow_find_layout("IntuiMessage"), mi);
        if (drain && shadow_lookup(ctx, mp) == drain)
            idcmp_restore(drain, im);
        else
            ReplyMsg(&im->ExecMessage);
        /* The last slot moved to i. */
    }
}

/* DeleteMsgPort does not drain. Cancel discarded verify requests as in
   CloseWindow so the reply cannot start an action on a live window. */
static void idcmp_strip(struct MsgPort *port, struct Window *w)
{
    struct IntuiMessage *im = idcmp_take(port, w, TRUE);
    while (im)
    {
        struct IntuiMessage *next = (struct IntuiMessage *)im->ExecMessage.mn_Node.ln_Succ;
        im->ExecMessage.mn_Node.ln_Succ = NULL;
        if (idcmp_verify(im))
        {
            im->IDCMPWindow = NULL;
            im->Code = im->Qualifier = 0;
        }
        ReplyMsg(&im->ExecMessage);
        im = next;
    }
}

static BOOL idcmp_release_window(struct M68KEmuContext *ctx, ULONG mw, struct Window *w, struct MsgPort *port, BOOL closing)
{
    ULONG mp = m68k_read32(ctx, mw + M68K_WIN_USERPORT);
    BOOL program = FALSE, shared = !mp || (port && idcmp_program_port(ctx, port));
    ULONG preferred = mp && shadow_lookup(ctx, mp) == port ? mp : 0;
    ULONG copy = 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        /* Prefer the window's address over stale aliases of a recycled
           native port. A store to UserPort alone can leave a different
           address in the window copy, so keep a fallback for close. */
        if (ctx->shadow_map[i].type == 4 && ctx->shadow_map[i].native_ptr == port &&
            (!preferred || copy != preferred))
            copy = ctx->shadow_map[i].m68k_addr;
        if (ctx->shadow_map[i].type != M68K_SHADOW_WINDOW) continue;
        struct Window *other = ctx->shadow_map[i].native_ptr;
        if (other == w && ctx->shadow_map[i].m68k_addr == mw)
            program = ctx->shadow_map[i].program_window;
        if (port && other && other != w && other->UserPort == port)
            shared = TRUE;
    }
    if (!port)
    {
        if (program) idcmp_retire_window(ctx, w, NULL);
        return TRUE;
    }
    if (!mp || (program && shared))
    {
        w->UserPort = NULL;
        m68k_write32(ctx, mw + M68K_WIN_USERPORT, 0);
    }
    else if (!m68k_devices_detach_port(ctx, port))
        return FALSE;
    if (program)
    {
        /* Stop new sends before draining a private port on disable.
           ModifyIDCMP sees NULL and window_userport_sync frees the copy. */
        BOOL deleting = !closing && !shared && preferred && copy == preferred;
        if (deleting) w->UserPort = NULL;
        idcmp_retire_window(ctx, w, closing && !shared ? port : NULL);
        if (!closing || shared) idcmp_strip(port, w);
        if (deleting) DeleteMsgPort(port);
    }
    if (closing && w->UserPort && copy && (program || copy == mp))
        shadow_destroy(ctx, shadow_find_layout("MsgPort"), copy);
    return TRUE;
}

/* A window class is about to free this Window and with it a port of its
   own, which a device request can name as its reply port. The port is
   returned when it goes with the window. FALSE while a request needs it.
   CloseWindow deletes any port it finds. When the native class is next
   (closing), take the Window off a port that the program made or another
   window uses, and return it as kept. */
BOOL m68k_window_detach(struct M68KEmuContext *ctx, struct Window *w, BOOL closing,
                        struct MsgPort **released, struct MsgPort **kept)
{
    struct MsgPort *port = w->UserPort;
    BOOL mapped = FALSE, shared;

    *released = *kept = NULL;
    if (!port)
        return TRUE;
    shared = idcmp_program_port(ctx, port);
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        const struct Window *other = ctx->shadow_map[i].native_ptr;
        if (ctx->shadow_map[i].saved_addr_only)
            continue;
        if (ctx->shadow_map[i].type == M68K_SHADOW_WINDOW && other && other != w && other->UserPort == port)
            shared = TRUE;
        if (ctx->shadow_map[i].native_ptr == port)
        {
            if (msgport_is_embedded_proc_port(ctx, ctx->shadow_map[i].m68k_addr))
                shared = TRUE;
            mapped = TRUE;
        }
    }
    if (shared)
    {
        if (closing)
        {
            w->UserPort = NULL;
            idcmp_strip(port, w);
            *kept = port;
        }
        return TRUE;
    }
    if (!mapped)
        return TRUE;
    if (!m68k_devices_detach_port(ctx, port))
        return FALSE;
    *released = port;
    return TRUE;
}

/* A twin walk must restart when shadow_destroy moved an entry. */
BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    BOOL moved = idcmp_retire(ctx, port, FALSE);
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].program_window)
        {
            struct Window *w = ctx->shadow_map[i].native_ptr;
            if (w->UserPort == port)
            {
                w->UserPort = NULL;
                m68k_write32(ctx, ctx->shadow_map[i].m68k_addr + M68K_WIN_USERPORT, 0);
                idcmp_strip(port, w);
            }
        }
    return moved;
}

/* ── dos.library thunks ──────────────────────────────────────────── */

/* -60: Output() -> D0=filehandle */
static IPTR thunk_dos_Output(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)m68k_fh_stream(ctx, Output());
}

/* -948: PutStr(D1=str) -> D0=result */
static IPTR thunk_dos_PutStr(struct M68KEmuContext *ctx, void *cpu)
{
    const char *str = (const char *)m68k_to_host(ctx, THUNK_D(1));
    if (!str) return -1;
    return (IPTR)PutStr(str);
}

/* -48: Write(D1=file, D2=buffer, D3=length) -> D0=actual */
static IPTR thunk_dos_Write(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR fh     = m68k_fh_in(ctx, THUNK_D(1), "Write");
    void *buf   = m68k_to_host(ctx, THUNK_D(2));
    LONG length = (LONG)THUNK_D(3);
    if (!buf) return -1;
    return (IPTR)Write(fh, buf, length);
}

/* -42: Read(D1=file, D2=buffer, D3=length) -> D0=actual */
static IPTR thunk_dos_Read(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR fh     = m68k_fh_in(ctx, THUNK_D(1), "Read");
    void *buf   = m68k_to_host(ctx, THUNK_D(2));
    LONG length = (LONG)THUNK_D(3);
    if (!buf) return -1;
    return (IPTR)Read(fh, buf, length);
}

/* -30: Open(D1=name, D2=accessMode) -> D0=filehandle */
static IPTR thunk_dos_Open(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = THUNK_D(1), handle;
    const char *name = (const char *)m68k_to_host(ctx, addr);
    LONG mode = (LONG)THUNK_D(2);
    BPTR file;

    if (!name || !memchr(name, 0, ctx->mem_size - addr))
        return 0;
    if (!(file = Open(name, mode)))
        return 0;
    if ((handle = m68k_fh_project(ctx, file)))
        return handle;
    Close(file);
    SetIoErr(ERROR_NO_FREE_STORE);
    return 0;
}

/* -36: Close(D1=file) -> D0=success */
static IPTR thunk_dos_Close(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_fh_close(ctx, THUNK_D(1));
}

/* -66: Seek(D1=file, D2=position, D3=offset) -> D0=oldPosition */
static IPTR thunk_dos_Seek(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR fh = m68k_fh_in(ctx, THUNK_D(1), "Seek");
    LONG pos = (LONG)THUNK_D(2);
    LONG mode = (LONG)THUNK_D(3);
    return (IPTR)Seek(fh, pos, mode);
}

/* Argument strings belong to the emulated Process of the task that calls,
   not to its native host and not to the program's first Process: a process
   the program started has its own, as FindTask(NULL) shows it. Guest code
   can change pr_Arguments directly as well as through SetArgStr. */
static ULONG m68k_argument_field(struct M68KEmuContext *ctx)
{
    ULONG proc = m68k_process_of(ctx, FindTask(NULL));

    return (!m68k_is_exec_task(ctx, proc) && m68k_in_mem(ctx, proc, M68K_PR_ARGUMENTS + 4))
        ? proc + M68K_PR_ARGUMENTS : 0;
}

static BOOL m68k_argument_string(struct M68KEmuContext *ctx, ULONG addr)
{
    return !addr || (m68k_in_mem(ctx, addr, 1) &&
        memchr(ctx->mem + addr, 0, ctx->mem_size - addr) != NULL);
}

/* -534: GetArgStr() -> D0=current guest argument string */
static IPTR thunk_dos_GetArgStr_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG field = m68k_argument_field(ctx), addr;

    (void)cpu;
    if (!field)
    {
        SetIoErr(ERROR_BAD_NUMBER);
        return 0;
    }
    addr = m68k_read32(ctx, field);
    if (!m68k_argument_string(ctx, addr))
    {
        SetIoErr(ERROR_BAD_NUMBER);
        return 0;
    }
    return addr;
}

/* -540: SetArgStr(D1=string) -> D0=old guest string; NULL is legal. */
static IPTR thunk_dos_SetArgStr_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG field = m68k_argument_field(ctx), addr = THUNK_D(1), old;

    if (!field || !m68k_write_allowed(ctx, field) ||
        !m68k_argument_string(ctx, addr))
    {
        SetIoErr(ERROR_BAD_NUMBER);
        return 0;
    }
    old = m68k_read32(ctx, field);
    if (!m68k_argument_string(ctx, old))
    {
        SetIoErr(ERROR_BAD_NUMBER);
        return 0;
    }
    m68k_write32(ctx, field, addr);
    /* The startup registers and native ReadArgs source keep their lifetime. */
    return old;
}

/* -294: SelectInput(D1=fh) and -300: SelectOutput(D1=fh) -> D0=the stream
   before. The native Process changes its stream, and the program's own
   Process shows the choice at once (m68k_process_stream_selected). */
static IPTR thunk_dos_SelectInput_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Task *me = FindTask(NULL);
    BPTR stream = m68k_fh_in(ctx, THUNK_D(1), "SelectInput");
    BPTR old = SelectInput(stream);

    m68k_process_stream_selected(ctx, m68k_process_of(ctx, me), me, 0, stream);
    return (IPTR)m68k_fh_stream(ctx, old);
}

static IPTR thunk_dos_SelectOutput_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Task *me = FindTask(NULL);
    BPTR stream = m68k_fh_in(ctx, THUNK_D(1), "SelectOutput");
    BPTR old = SelectOutput(stream);

    m68k_process_stream_selected(ctx, m68k_process_of(ctx, me), me, 1, stream);
    return (IPTR)m68k_fh_stream(ctx, old);
}

/* -132: IoErr() -> D0=result */
static IPTR thunk_dos_IoErr(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)IoErr();
}

/* -462: SetIoErr(D1=result) -> D0=previous */
static IPTR thunk_dos_SetIoErr(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)SetIoErr((LONG)THUNK_D(1));
}

/* -84: Lock(D1=name, D2=type) -> D0=lock */
static IPTR thunk_dos_Lock(struct M68KEmuContext *ctx, void *cpu)
{
    const char *name = (const char *)m68k_to_host(ctx, THUNK_D(1));
    LONG type = (LONG)THUNK_D(2);
    if (!name) return 0;
    return (IPTR)m68k_lock_out(ctx, Lock(name, type));
}

/* If the calling process is about to free the last owned hold of a lock it
   installed via CurrentDir(), detach native and guest pr_CurrentDir to BNULL
   first so pr_CurrentDir never dangles and DosEntry never double-frees.
   Checks pr_CurrentDir before looking up task state with m68k_ts_find() so
   foreign callers do not get a task state allocated as a side effect. */
static void m68k_curdir_before_free(struct M68KEmuContext *ctx, BPTR l, ULONG v)
{
    struct Task *task;
    struct M68KTaskState *ts;

    if (l == BNULL || !m68k_lock_owned_last(ctx, v))
        return;
    task = FindTask(NULL);
    if (!task || task->tc_Node.ln_Type != NT_PROCESS ||
        ((struct Process *)task)->pr_CurrentDir != l)
        return;
    ts = m68k_ts_find(ctx, task);
    if (ts && ts->curdir_put == l)
    {
        CurrentDir(BNULL);
        ts->curdir_put = BNULL;
        m68k_process_curdir_selected(ctx, task, BNULL);
    }
}

/* -90: UnLock(D1=lock) */
static IPTR thunk_dos_UnLock(struct M68KEmuContext *ctx, void *cpu)
{
    BOOL ok;
    BPTR l = m68k_lock_in(ctx, THUNK_D(1), &ok);   /* only an owned lock the program holds */

    if (!ok)
    {
        m68k_lock_refused(ctx, THUNK_D(1), "UnLock");
        return 0;
    }
    m68k_curdir_before_free(ctx, l, THUNK_D(1));
    UnLock(l);   /* every time: native DOS counts the holders of a lock it shares */
    m68k_lock_release(ctx, THUNK_D(1));
    return 0;
}

/* -72: DeleteFile(D1=name) -> D0=success */
static IPTR thunk_dos_DeleteFile(struct M68KEmuContext *ctx, void *cpu)
{
    const char *name = (const char *)m68k_to_host(ctx, THUNK_D(1));
    if (!name) return 0;
    return (IPTR)DeleteFile(name);
}

/* -444: MakeLink(D1=name, D2=dest, D3=soft) -> D0=success */
static IPTR thunk_dos_MakeLink_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG name = THUNK_D(1), value = THUNK_D(2);
    LONG soft = (LONG)THUNK_D(3);
    SIPTR dest;

    /* The handler reads the name and a soft link's target up to their NUL,
       so both must end inside program memory. */
    if (!m68k_in_mem(ctx, name, 1) || !memchr(ctx->mem + name, 0, ctx->mem_size - name))
    {
        SetIoErr(ERROR_REQUIRED_ARG_MISSING);
        return DOSFALSE;
    }
    if (soft)
    {
        if (!m68k_in_mem(ctx, value, 1) ||
            !memchr(ctx->mem + value, 0, ctx->mem_size - value))
        {
            SetIoErr(ERROR_REQUIRED_ARG_MISSING);
            return DOSFALSE;
        }
        dest = (SIPTR)(ctx->mem + value);
    }
    else
    {
        BOOL ok;
        dest = (SIPTR)m68k_lock_read(ctx, value, &ok);
        if (!ok)
        {
            SetIoErr(ERROR_INVALID_LOCK);
            return DOSFALSE;
        }
    }
    return (IPTR)MakeLink((CONST_STRPTR)(ctx->mem + name), dest, soft);
}

/* -78: Rename(D1=oldName, D2=newName) -> D0=success */
static IPTR thunk_dos_Rename(struct M68KEmuContext *ctx, void *cpu)
{
    const char *old = (const char *)m68k_to_host(ctx, THUNK_D(1));
    const char *new_ = (const char *)m68k_to_host(ctx, THUNK_D(2));
    if (!old || !new_) return 0;
    return (IPTR)Rename(old, new_);
}

/* -954: VPrintf(D1=format, D2=argArray) -> D0=count */
/* -342: FPuts(D1=fh, D2=str) -> D0=result */
static IPTR thunk_dos_FPuts(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR fh = m68k_fh_in(ctx, THUNK_D(1), "FPuts");
    const char *str = (const char *)m68k_to_host(ctx, THUNK_D(2));
    if (!str) return -1;
    return (IPTR)FPuts(fh, str);
}

/* -198: Delay(D1=timeout) */
static IPTR thunk_dos_Delay(struct M68KEmuContext *ctx, void *cpu)
{
    m68k_window_flags_in(ctx);
    m68k_delay_ticks(ctx, (ULONG)THUNK_D(1));
    idcmp_publish(ctx);
    return 0;
}

/* -576: GetProgramName(D1=buf, D2=len) -> D0=success */
static IPTR thunk_dos_GetProgramName(struct M68KEmuContext *ctx, void *cpu)
{
    void *buf = m68k_to_host(ctx, THUNK_D(1));
    LONG len = (LONG)THUNK_D(2);
    if (!buf || len <= 0) return 0;
    if (ctx->program_name[0]) {
        LONG slen = (LONG)strnlen(ctx->program_name, sizeof(ctx->program_name) - 1);
        if (slen >= len) slen = len - 1;
        memcpy(buf, ctx->program_name, slen);
        ((char *)buf)[slen] = 0;
        return 1;
    }
    return 0;
}

/* -126: CurrentDir(D1=lock) -> D0=oldLock */
static IPTR thunk_dos_CurrentDir(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG v = THUNK_D(1);
    BOOL ok;
    BPTR lock = m68k_lock_current_in(ctx, v, &ok);

    if (!ok)
    {
        struct Task *task = FindTask(NULL);

        m68k_lock_read_refused(ctx, v, "CurrentDir");
        SetIoErr(ERROR_INVALID_LOCK);
        if (task && task->tc_Node.ln_Type == NT_PROCESS)
            return (IPTR)m68k_lock_current_unchanged(ctx, ((struct Process *)task)->pr_CurrentDir);
        return 0;
    }
    {
        struct Task *task = FindTask(NULL);
        struct M68KTaskState *ts = m68k_ts(ctx);   /* each process has its own current directory */
        BPTR old = CurrentDir(lock);
        BOOL put = old == ts->curdir_put;
        BOOL kept = old && ctx->curdir_caller_task == task && old == ctx->curdir_kept;

        m68k_process_curdir_selected(ctx, task, lock);
        if (old == lock)   /* putting in the one already in changes nothing */
            return (IPTR)m68k_lock_current_unchanged(ctx, old);
        ts->curdir_put = lock;
        if (kept)
            return (IPTR)m68k_lock_current_unchanged(ctx, old);
        /* A directory the program put in is still counted in its handle; if
           its slot is already gone (freed or taken elsewhere), hand back a
           borrowed handle so UnLock(CurrentDir(x)) cannot double-free it.
           One native DOS put in (the process's first, NP_CurrentDir) was
           counted for nobody: it is the program's now, one hold more if the
           program holds the same lock already (a handler that shares one lock
           structure between shared locks) */
        return (IPTR)(old && !put ? m68k_lock_taken(ctx, old) : m68k_lock_current_unchanged(ctx, old));
    }
}

/* -594: SetProgramDir(D1=lock) -> D0=oldLock: an exchange (DOS does not copy
   the lock). The lock put in is the process's while it is the program
   directory, so a lock the program owned is borrowed until it comes back;
   the lock given back is the program's, unless it was put in from a lock
   the program did not own, or it is the one just put in, or it is the
   caller's when the program runs in the caller's process: then it keeps
   the mark it has. A lock the program holds more than once (a handler
   that shares one lock structure) gives one hold to the process and stays
   owned for the others */
static IPTR thunk_dos_SetProgramDir(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KTaskState *ts = m68k_ts(ctx);   /* each process has its own program directory */
    ULONG v = THUNK_D(1), i = (v - M68KEMU_HANDLE_BASE) / 4;
    BPTR arg_lock = m68k_bptr_in(ctx, v);
    /* The slot m68k_bptr_in() took the value from, so the lock put in and the claim on it are one */
    BOOL mine = arg_lock && v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4
                && ctx->handles && i < ctx->num_handles && ctx->handle_lock[i] == M68KEMU_LOCK_OWNED;
    BPTR _ret = SetProgramDir(arg_lock);
    ULONG r = (_ret && (_ret == ts->home_borrowed || _ret == arg_lock || _ret == ctx->home_kept)) ? m68k_bptr_out(ctx, _ret) : m68k_lock_taken(ctx, _ret);   /* not given up: the mark it has stays */

    if (mine && arg_lock != _ret && ctx->handle_owned[i] > 1)
        ctx->handle_owned[i]--;
    else if (mine && arg_lock != _ret)
        ctx->handle_lock[i] = M68KEMU_LOCK_BORROWED;
    if (arg_lock != _ret)   /* putting in the one already in changes nothing */
        ts->home_borrowed = (arg_lock && !mine) ? arg_lock : BNULL;
    return (IPTR)r;
}

/* -600: GetProgramDir() -> D0=lock */
static IPTR thunk_dos_GetProgramDir(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR _ret = GetProgramDir();
    /* Borrowed, not the program's to free; one put in from a value the
       program did not own keeps the mark its slot has (none for a value
       of another kind, or for one retired) */
    if (_ret && _ret == m68k_ts(ctx)->home_borrowed)
        return (IPTR)m68k_bptr_out(ctx, _ret);
    return (IPTR)m68k_lock_borrowed(ctx, _ret);
}


/* -798: ReadArgs(D1=template, D2=array, D3=rdargs) -> D0=rdargs */
/* Template entry kinds that decide how a ReadArgs() result is copied */
#define RDA_KIND_STRING 0
#define RDA_KIND_SWITCH 1
#define RDA_KIND_NUMBER 2
#define RDA_KIND_MULTI  3

static int rda_kinds(const char *tmpl, UBYTE *kind, int maxargs)
{
    int n = 0, k = RDA_KIND_STRING;
    const char *p;

    for (p = tmpl; ; p++)
    {
        if (*p == '/')
        {
            char c = p[1];
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (c == 'S' || c == 'T') k = RDA_KIND_SWITCH;
            else if (c == 'N') k = RDA_KIND_NUMBER;
            else if (c == 'M') k = RDA_KIND_MULTI;
        }
        else if (*p == ',' || *p == '\0')
        {
            if (n < maxargs)
                kind[n] = k;
            n++;
            k = RDA_KIND_STRING;
            if (*p == '\0')
                break;
        }
    }
    return n;
}

/* Only a DOS_RDARGS shadow owns a native DOS object. A program can also
   put the same 32-byte structure on its stack or in its data. */
static struct RDArgs *rda_object(struct M68KEmuContext *ctx, ULONG m)
{
    const struct M68KStructLayout *layout = shadow_find_layout("RDArgs");

    for (UWORD i = 0; layout && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m &&
            ctx->shadow_map[i].type == layout->shadow_type)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

static LONG rda_input(struct M68KEmuContext *ctx, ULONG m, struct RDArgs *rd, UBYTE **work)
{
    ULONG src = m68k_read32(ctx, m);
    LONG len = (LONG)m68k_read32(ctx, m + 4);
    LONG cur = (LONG)m68k_read32(ctx, m + 8);
    ULONG buf = m68k_read32(ctx, m + 16);
    LONG size = (LONG)m68k_read32(ctx, m + 20);
    ULONG help = m68k_read32(ctx, m + 24);

    /* /F can inspect the byte at CS_Length. Never import RDA_DAList or
       the native flag that tells FreeArgs to free the structure itself. */
    if ((src && (cur < 0 || cur > len || !m68k_in_mem(ctx, src, (ULONG)len + 1))) ||
        !m68k_argument_string(ctx, help))
        return ERROR_BAD_NUMBER;
    rd->RDA_Source.CS_Buffer = m68k_to_host(ctx, src);
    rd->RDA_Source.CS_Length = len;
    rd->RDA_Source.CS_CurChr = cur;
    rd->RDA_ExtHelp = m68k_to_host(ctx, help);
    rd->RDA_Flags = m68k_read32(ctx, m + 28) & (RDAF_STDIN | RDAF_NOALLOC | RDAF_NOPROMPT);
    rd->RDA_BufSiz = size;
    rd->RDA_Buffer = NULL;
    if (rd->RDA_Flags & RDAF_NOALLOC)
    {
        /* Native FreeArgs calls FreeVec on the successful parse's string
           buffer even for NOALLOC. Give it a private copy it can free. */
        if (size <= 0 || !m68k_in_mem(ctx, buf, size) ||
            m68k_guest_write_guarded(ctx, buf, size))
            return ERROR_NO_FREE_STORE;
        rd->RDA_Buffer = AllocVec(size, MEMF_ANY);
        if (!rd->RDA_Buffer)
            return ERROR_NO_FREE_STORE;
        *work = ctx->mem + buf;
        CopyMem(*work, rd->RDA_Buffer, size);
    }
    return 0;
}

static LONG rda_prepare(struct M68KEmuContext *ctx, struct M68KReadArgs *call,
                        ULONG m, UBYTE **work)
{
    struct RDArgs *rd;
    LONG error;

    if (!m68k_in_mem(ctx, m, 32) || !m68k_write_allowed(ctx, m + 8) ||
        !m68k_write_allowed(ctx, m + 28))
        return ERROR_BAD_NUMBER;
    rd = rda_object(ctx, m);
    if (!rd)
    {
        if (shadow_lookup(ctx, m))
            return ERROR_BAD_NUMBER;
        rd = AllocVec(sizeof(*rd), MEMF_CLEAR);
        if (!rd)
            return ERROR_NO_FREE_STORE;
        call->temporary = TRUE;
    }
    error = rda_input(ctx, m, rd, work);
    if (!error)
        call->rd = rd;
    else if (call->temporary)
        FreeVec(rd);
    return error;
}

static LONG rda_parse(struct M68KEmuContext *ctx, struct M68KReadArgs *call,
                      ULONG m, const char *tmpl, SIPTR *array)
{
    UBYTE *work = NULL;
    LONG error = (m) ? rda_prepare(ctx, call, m, &work) : 0;
    struct RDArgs *rd = call->rd;

    if (error)
        return error;
    call->rd = ReadArgs((CONST_STRPTR)tmpl, array, rd);
    error = (call->rd) ? 0 : IoErr();
    if (rd)
    {
        if (work && call->rd)
            CopyMem(rd->RDA_Buffer, work, rd->RDA_BufSiz);
        else if (work)
            FreeVec(rd->RDA_Buffer);
        m68k_write32(ctx, m + 8, rd->RDA_Source.CS_CurChr);
        m68k_write32(ctx, m + 28, rd->RDA_Flags);
        if (!call->rd && call->temporary)
            FreeVec(rd);
    }
    return error;
}

/* With no destination, count the same bytes the copy pass will use. */
static void rda_string(UBYTE *dest, ULONG *pos, const char *s)
{
    do
    {
        if (dest)
            dest[*pos] = *s;
        (*pos)++;
    } while (*s++);
}

static ULONG rda_value(struct M68KEmuContext *ctx, ULONG *pos, UBYTE kind, SIPTR value)
{
    ULONG start = *pos;
    UBYTE *dest = (ctx) ? ctx->mem : NULL;

    if (!value || kind == RDA_KIND_SWITCH)
        return (ULONG)value;
    if (kind == RDA_KIND_NUMBER)
    {
        if (ctx)
            m68k_write32(ctx, start, (ULONG)*(LONG *)value);
        *pos += sizeof(LONG);
    }
    else if (kind == RDA_KIND_MULTI)
    {
        char **items = (char **)value;
        ULONG count = 0;

        while (items[count])
            count++;
        *pos += (count + 1) * 4;
        for (ULONG j = 0; j < count; j++)
        {
            if (ctx)
                m68k_write32(ctx, start + j * 4, *pos);
            rda_string(dest, pos, items[j]);
        }
        if (ctx)
            m68k_write32(ctx, start + count * 4, 0);
    }
    else
        rda_string(dest, pos, (const char *)value);
    *pos = (*pos + 3) & ~3;
    return start;
}

static LONG rda_results(struct M68KEmuContext *ctx, struct M68KReadArgs *call,
                        ULONG array, SIPTR *values, UBYTE *kind, int nargs)
{
    ULONG pos = 0;

    for (int i = 0; i < nargs; i++)
        rda_value(NULL, &pos, kind[i], values[i]);
    if (pos)
    {
        call->addr = M68KEmu_HeapAlloc(ctx, pos, 0);
        if (!call->addr)
            return ERROR_NO_FREE_STORE;
        call->size = pos;
    }
    pos = call->addr;
    for (int i = 0; i < nargs; i++)
        m68k_write32(ctx, array + i * 4, rda_value(ctx, &pos, kind[i], values[i]));
    return 0;
}

static void rda_release(struct M68KEmuContext *ctx, struct M68KReadArgs *call)
{
    if (call->size)
        M68KEmu_HeapFree(ctx, call->addr, call->size);
    if (call->key >= M68KEMU_HANDLE_BASE)
        m68k_bptr_drop(ctx, call->key);
    FreeArgs(call->rd);
    if (call->temporary)
        FreeVec(call->rd);
    memset(call, 0, sizeof(*call));
}

static struct M68KReadArgs *rda_find(struct M68KEmuContext *ctx, ULONG key)
{
    for (int i = 0; i < M68KEMU_MAX_RDARGS; i++)
        if (ctx->rdargs_blocks[i].key == key)
            return &ctx->rdargs_blocks[i];
    return NULL;
}

static LONG rda_defaults(struct M68KEmuContext *ctx, ULONG m68k_array, SIPTR *host_array,
                         UBYTE *kind, int nargs)
{
    for (int i = 0; i < nargs; i++)
    {
        ULONG v = m68k_read32(ctx, m68k_array + i * 4);
        /* defaults: numbers and strings the program points at in containment */
        if (v && kind[i] == RDA_KIND_NUMBER)
        {
            LONG *def = AllocMem(sizeof(LONG), MEMF_ANY);
            if (!def)
                return ERROR_NO_FREE_STORE;
            *def = (LONG)m68k_read32(ctx, v);
            host_array[i] = (SIPTR)def;
            host_array[nargs + i] = (SIPTR)def;     /* ours, freed below */
        }
        else if (v && kind[i] == RDA_KIND_STRING)
        {
            if (!m68k_argument_string(ctx, v))
                return ERROR_BAD_NUMBER;
            host_array[i] = (SIPTR)m68k_to_host(ctx, v);
        }
        else
            host_array[i] = (SIPTR)v;
    }
    return 0;
}

static IPTR thunk_dos_ReadArgs(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG name = THUNK_D(1), array = THUNK_D(2), m = THUNK_D(3);
    const char *tmpl = m68k_to_host(ctx, name);
    UBYTE kind[64];
    struct M68KReadArgs *slot = rda_find(ctx, 0);
    struct M68KReadArgs call = {0};
    SIPTR *values;
    int nargs;
    LONG error;

    if (!tmpl || !m68k_argument_string(ctx, name) ||
        (nargs = rda_kinds(tmpl, kind, sizeof(kind))) > (int)sizeof(kind))
    {
        SetIoErr(ERROR_BAD_TEMPLATE);
        return 0;
    }
    if (m && rda_find(ctx, m))
    {
        SetIoErr(ERROR_OBJECT_IN_USE);
        return 0;
    }
    if (!slot || !(values = AllocMem(2 * nargs * sizeof(SIPTR), MEMF_CLEAR)))
    {
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }

    error = rda_defaults(ctx, array, values, kind, nargs);
    if (!error)
        error = rda_parse(ctx, &call, m, tmpl, values);
    if (call.rd)
    {
        call.key = (m) ? m : m68k_bptr_out(ctx, (BPTR)call.rd);
        error = (call.key) ? rda_results(ctx, &call, array, values, kind, nargs)
                           : ERROR_NO_FREE_STORE;
        if (error)
            rda_release(ctx, &call);
        else
            *slot = call;
    }
    for (int i = 0; i < nargs; i++)
        if (values[nargs + i])
            FreeMem((APTR)values[nargs + i], sizeof(LONG));
    FreeMem(values, 2 * nargs * sizeof(SIPTR));
    if (!call.rd)
        SetIoErr(error);
    return call.key;
}

/* -858: FreeArgs(D1=rdargs) */
static IPTR thunk_dos_FreeArgs(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_D(1);
    struct M68KReadArgs *call = (m) ? rda_find(ctx, m) : NULL;

    if (call)
        rda_release(ctx, call);
    return 0;
}

static void rda_free_object(struct M68KEmuContext *ctx, ULONG m)
{
    struct RDArgs *rd = rda_object(ctx, m);

    if (rd)
    {
        struct M68KReadArgs *call = rda_find(ctx, m);

        if (call)
            rda_release(ctx, call);
        FreeDosObject(DOS_RDARGS, rd);
        shadow_destroy(ctx, shadow_find_layout("RDArgs"), m);
    }
}


/* -54: Input() -> D0=filehandle */
static IPTR thunk_dos_Input(struct M68KEmuContext *ctx, void *cpu)
{
    return (IPTR)m68k_fh_stream(ctx, Input());
}


/* ── DOS: ExNext/ExAll ── */

/* Helper: copy native FIB fields to m68k FIB in containment */
static void fib_to_m68k(struct M68KEmuContext *ctx, ULONG m68k_fib, struct FileInfoBlock *fib)
{
    m68k_write32(ctx, m68k_fib + M68K_FIB_DISKKEY,     fib->fib_DiskKey);
    m68k_write32(ctx, m68k_fib + M68K_FIB_DIRENTRYTYPE, fib->fib_DirEntryType);
    memcpy(ctx->mem + m68k_fib + M68K_FIB_FILENAME, fib->fib_FileName, M68K_FIB_FILENAME_SIZE);
    m68k_write32(ctx, m68k_fib + M68K_FIB_PROTECTION, fib->fib_Protection);
    m68k_write32(ctx, m68k_fib + M68K_FIB_ENTRYTYPE,  fib->fib_EntryType);
    m68k_write32(ctx, m68k_fib + M68K_FIB_SIZE,       fib->fib_Size);
    m68k_write32(ctx, m68k_fib + M68K_FIB_NUMBLOCKS,  fib->fib_NumBlocks);
    m68k_write32(ctx, m68k_fib + M68K_FIB_DATE_DAYS,   fib->fib_Date.ds_Days);
    m68k_write32(ctx, m68k_fib + M68K_FIB_DATE_MINUTE, fib->fib_Date.ds_Minute);
    m68k_write32(ctx, m68k_fib + M68K_FIB_DATE_TICK,   fib->fib_Date.ds_Tick);
    memcpy(ctx->mem + m68k_fib + M68K_FIB_COMMENT, fib->fib_Comment, M68K_FIB_COMMENT_SIZE);
    m68k_write16(ctx, m68k_fib + M68K_FIB_OWNERUID, fib->fib_OwnerUID);
    m68k_write16(ctx, m68k_fib + M68K_FIB_OWNERGID, fib->fib_OwnerGID);
}

/* -102: Examine(D1=lock, D2=fib) -> D0=success */
/* The native FIB behind one of the program's: ExNext's place is in the
   native fib_DiskKey, which a 68k FIB cannot hold. A FIB from AllocDosObject
   has its own; others share a small table, oldest reused first. */
static struct FileInfoBlock *fib_native(struct M68KEmuContext *ctx, ULONG mf)
{
    const struct M68KStructLayout *l = shadow_find_layout("FileInfoBlock");
    struct FileInfoBlock *n;
    ULONG k;

    for (UWORD i = 0; l && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mf && ctx->shadow_map[i].type == l->shadow_type)
            return ctx->shadow_map[i].native_ptr;
    for (k = 0; k < 16; k++)
        if (ctx->fibs[k].m68k == mf && ctx->fibs[k].native)
            return ctx->fibs[k].native;
    k = ctx->fib_next++ & 15;
    if (!ctx->fibs[k].native && !(ctx->fibs[k].native = AllocDosObject(DOS_FIB, NULL)))
        return NULL;
    n = ctx->fibs[k].native;
    memset(n, 0, sizeof(*n));
    /* a FIB the program filled by other means: its own state */
    n->fib_DiskKey = m68k_read32(ctx, mf + M68K_FIB_DISKKEY);
    n->fib_DirEntryType = m68k_read32(ctx, mf + M68K_FIB_DIRENTRYTYPE);
    ctx->fibs[k].m68k = mf;
    return n;
}

static IPTR thunk_dos_Examine(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR lock = m68k_bptr_in(ctx, THUNK_D(1));
    ULONG m68k_fib = THUNK_D(2);
    struct FileInfoBlock *fib;
    LONG ok;

    if (!m68k_in_mem(ctx, m68k_fib, 260) || !(fib = fib_native(ctx, m68k_fib)))
        return 0;
    ok = Examine(lock, fib);
    if (ok) fib_to_m68k(ctx, m68k_fib, fib);
    return ok;
}

/* ── DosList entries for 68k code: NextDosEntry() and FindDosEntry() hand
   out m68k copies (made once per native entry) in the
   68k layout: dol_Next 0, dol_Type 4, dol_Task 8, dol_Lock 12, the union
   at 16 (device: Handler, StackSize, Priority, Startup, SegList, GlobVec;
   volume: VolumeDate, LockList, DiskType; assign: AssignName, List),
   dol_Name 40. A device's FileSysStartupMsg and DosEnvec are copied too. ── */
#define SHADOW_DOSLIST 12
#define M68K_DOL_SIZE  44

static ULONG m68k_bstr_copy(struct M68KEmuContext *ctx, BSTR b)
{
    ULONG len, m;

    if (!b)
        return 0;
    len = AROS_BSTR_strlen(b);
    if (len > 255)
        len = 255;
    if (!(m = M68KEmu_HeapAlloc(ctx, len + 2, MEMF_CLEAR)))
        return 0;
    ctx->mem[m] = (UBYTE)len;
    memcpy(ctx->mem + m + 1, AROS_BSTR_ADDR(b), len);
    return m >> 2;
}

static ULONG m68k_fssm_copy(struct M68KEmuContext *ctx, struct FileSysStartupMsg *fssm)
{
    struct DosEnvec *de;
    ULONG m, md = 0, n, i;

    if (!fssm || !TypeOfMem(fssm))
        return 0;
    if (!(m = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR)))
        return 0;
    m68k_write32(ctx, m, fssm->fssm_Unit);
    m68k_write32(ctx, m + 4, m68k_bstr_copy(ctx, fssm->fssm_Device));
    m68k_write32(ctx, m + 12, fssm->fssm_Flags);
    de = (struct DosEnvec *)BADDR(fssm->fssm_Environ);
    if (de && TypeOfMem(de))
    {
        n = de->de_TableSize;
        if (n > DE_BOOTBLOCKS)
            n = DE_BOOTBLOCKS;
        if ((md = M68KEmu_HeapAlloc(ctx, (n + 1) * 4, MEMF_CLEAR)))
            for (i = 0; i <= n; i++)
                m68k_write32(ctx, md + i * 4, (ULONG)((IPTR *)de)[i]);
    }
    m68k_write32(ctx, m + 8, md >> 2);
    return m >> 2;
}

static ULONG m68k_doslist_out(struct M68KEmuContext *ctx, struct DosList *dol)
{
    ULONG m = 0;
    UWORD i;

    if (!dol)
        return 0;
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].native_ptr == dol && ctx->shadow_map[i].type == SHADOW_DOSLIST)
            return ctx->shadow_map[i].m68k_addr;
    if (!(m = M68KEmu_HeapAlloc(ctx, M68K_DOL_SIZE, MEMF_CLEAR)))
        return 0;
    if (!shadow_register(ctx, m, dol, SHADOW_DOSLIST))
    {
        M68KEmu_HeapFree(ctx, m, M68K_DOL_SIZE);
        return 0;
    }
    m68k_write32(ctx, m + 4, dol->dol_Type);
    m68k_write32(ctx, m + 8, dol->dol_Task ? m68k_bptr_out(ctx, (BPTR)dol->dol_Task) : 0);
    m68k_write32(ctx, m + 12, m68k_bptr_out(ctx, dol->dol_Lock));
    switch (dol->dol_Type)
    {
    case DLT_DEVICE:
        m68k_write32(ctx, m + 16, m68k_bstr_copy(ctx, dol->dol_misc.dol_handler.dol_Handler));
        m68k_write32(ctx, m + 20, dol->dol_misc.dol_handler.dol_StackSize);
        m68k_write32(ctx, m + 24, dol->dol_misc.dol_handler.dol_Priority);
        {
            BPTR st = (BPTR)dol->dol_misc.dol_handler.dol_Startup;
            /* small values are handler arguments, not a message */
            if ((IPTR)st > 0x1000)
                m68k_write32(ctx, m + 28, m68k_fssm_copy(ctx, (struct FileSysStartupMsg *)BADDR(st)));
            else
                m68k_write32(ctx, m + 28, (ULONG)(IPTR)st);
        }
        m68k_write32(ctx, m + 32, m68k_bptr_out(ctx, dol->dol_misc.dol_handler.dol_SegList));
        break;
    case DLT_VOLUME:
        m68k_write32(ctx, m + 16, dol->dol_misc.dol_volume.dol_VolumeDate.ds_Days);
        m68k_write32(ctx, m + 20, dol->dol_misc.dol_volume.dol_VolumeDate.ds_Minute);
        m68k_write32(ctx, m + 24, dol->dol_misc.dol_volume.dol_VolumeDate.ds_Tick);
        m68k_write32(ctx, m + 32, dol->dol_misc.dol_volume.dol_DiskType);
        break;
    default:
        if (dol->dol_misc.dol_assign.dol_AssignName)
        {
            const char *an = (const char *)dol->dol_misc.dol_assign.dol_AssignName;
            ULONG len = strnlen(an, 255), ma = M68KEmu_HeapAlloc(ctx, len + 1, 0);
            if (ma)
            {
                memcpy(ctx->mem + ma, an, len);
                ctx->mem[ma + len] = 0;
                m68k_write32(ctx, m + 16, ma);
            }
        }
        break;
    }
    m68k_write32(ctx, m + 40, m68k_bstr_copy(ctx, dol->dol_Name));
    return m;
}

/* the native DosList of a copy the program was given, or NULL */
static struct DosList *m68k_doslist_copy_in(struct M68KEmuContext *ctx, ULONG v)
{
    UWORD i;

    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == v && ctx->shadow_map[i].type == SHADOW_DOSLIST)
            return (struct DosList *)ctx->shadow_map[i].native_ptr;
    return NULL;
}

/* the cursor a program passes back: our copy, or the LockDosList() handle */
static struct DosList *m68k_doslist_in(struct M68KEmuContext *ctx, ULONG v)
{
    struct DosList *dol = m68k_doslist_copy_in(ctx, v);

    return dol ? dol : (struct DosList *)m68k_bptr_in(ctx, v);
}

/* dos -690: NextDosEntry(D1=dlist, D2=flags) */
static IPTR thunk_dos_NextDosEntry_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct DosList *dol = m68k_doslist_in(ctx, THUNK_D(1));

    return dol ? m68k_doslist_out(ctx, NextDosEntry(dol, THUNK_D(2))) : 0;
}

/* dos -684: FindDosEntry(D1=dlist, D2=name, D3=flags) */
static IPTR thunk_dos_FindDosEntry_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct DosList *dol = m68k_doslist_in(ctx, THUNK_D(1));
    CONST_STRPTR name = (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(2));

    return dol ? m68k_doslist_out(ctx, FindDosEntry(dol, name, THUNK_D(3))) : 0;
}

/* an InfoData in 68k layout: nine longs, the volume node as a BPTR to its
   m68k DosList copy */
static void infodata_out(struct M68KEmuContext *ctx, ULONG mi, struct InfoData *id)
{
        m68k_write32(ctx, mi + 0,  id->id_NumSoftErrors);
        m68k_write32(ctx, mi + 4,  id->id_UnitNumber);
        m68k_write32(ctx, mi + 8,  id->id_DiskState);
        m68k_write32(ctx, mi + 12, id->id_NumBlocks);
        m68k_write32(ctx, mi + 16, id->id_NumBlocksUsed);
        m68k_write32(ctx, mi + 20, id->id_BytesPerBlock);
        m68k_write32(ctx, mi + 24, id->id_DiskType);
        m68k_write32(ctx, mi + 28, m68k_doslist_out(ctx, (struct DosList *)BADDR(id->id_VolumeNode)) >> 2);
        m68k_write32(ctx, mi + 32, id->id_InUse);
}

/* dos -114: Info(D1=lock, D2=infodata) */
static IPTR thunk_dos_Info_m(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR lock = m68k_bptr_in(ctx, THUNK_D(1));
    ULONG mi = THUNK_D(2);
    struct InfoData *id;
    LONG ok;

    if (!m68k_in_mem(ctx, mi, 36) || !(id = AllocMem(sizeof(*id), MEMF_CLEAR)))
        return 0;
    ok = Info(lock, id);
    if (ok)
        infodata_out(ctx, mi, id);
    FreeMem(id, sizeof(*id));
    return ok;
}

/* -390: ExamineFH(D1=fh, D2=fib) -> D0=success */
static IPTR thunk_dos_ExamineFH_m(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR fh = m68k_fh_in(ctx, THUNK_D(1), "ExamineFH");
    ULONG m68k_fib = THUNK_D(2);
    struct FileInfoBlock *fib;
    LONG ok;

    if (!m68k_fib || !(fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL)))
        return 0;
    ok = ExamineFH(fh, fib);
    if (ok) fib_to_m68k(ctx, m68k_fib, fib);
    FreeDosObject(DOS_FIB, fib);
    return ok;
}

static IPTR thunk_dos_ExNext(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR lock = m68k_bptr_in(ctx, THUNK_D(1));
    ULONG m68k_fib = THUNK_D(2);
    struct FileInfoBlock *fib;
    LONG ok;

    if (!m68k_in_mem(ctx, m68k_fib, 260) || !(fib = fib_native(ctx, m68k_fib)))
        return 0;
    ok = ExNext(lock, fib);
    if (ok) fib_to_m68k(ctx, m68k_fib, fib);
    return ok;
}

/* ExAll with the program's ExAllControl (16 bytes in its memory, a native
   one behind it, shadow type 18) and its buffer, filled with ExAllData in
   68k layout: ed_Next 0, ed_Name 4, ed_Type 8, ed_Size 12, ed_Prot 16,
   ed_Days 20, ed_Mins 24, ed_Ticks 28, ed_Comment 32, ed_OwnerUID/GID 36.
   The tag is one of those below the generated layouts': it was 35, the
   number of the BitMap layout, which FreeBitMap() tells its bitmaps by. */
#define SHADOW_EXALL 18

static ULONG exall_control_new(struct M68KEmuContext *ctx)
{
    struct ExAllControl *n = AllocDosObject(DOS_EXALLCONTROL, NULL);
    ULONG m;

    if (!n)
        return 0;
    if (!(m = M68KEmu_HeapAlloc(ctx, 16, 0)))
    {
        FreeDosObject(DOS_EXALLCONTROL, n);
        return 0;
    }
    memset(ctx->mem + m, 0, 16);
    shadow_register(ctx, m, n, SHADOW_EXALL);
    return m;
}

static struct ExAllControl *exall_control(struct M68KEmuContext *ctx, ULONG m)
{
    for (UWORD i = 0; m && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m && ctx->shadow_map[i].type == SHADOW_EXALL)
            return (struct ExAllControl *)ctx->shadow_map[i].native_ptr;
    return NULL;
}

static IPTR thunk_dos_ExAll(struct M68KEmuContext *ctx, void *cpu)
{
    /* m68k ExAllData sizes per type; ED_SIZE64 adds ed_Size64 at 40 */
    static const UBYTE recsize[9] = { 8, 8, 12, 16, 20, 32, 36, 40, 48 };
    BOOL ok;
    BPTR lock = m68k_lock_read(ctx, THUNK_D(1), &ok);   /* native ExAll takes the handler from the lock */
    ULONG mbuf = THUNK_D(2), size = THUNK_D(3), type = THUNK_D(4), mctl = THUNK_D(5);
    struct ExAllControl *eac = exall_control(ctx, mctl);
    struct ExAllData *ed;
    ULONG p, prev = 0, n = 0;
    APTR nbuf;
    LONG more, err;

    if (!eac || size < 8 || !m68k_in_mem(ctx, mbuf, size))
    {
        SetIoErr(ERROR_BAD_NUMBER);
        return DOSFALSE;
    }
    if (!ok)   /* no lock the program holds: no native call, no entries */
    {
        m68k_lock_read_refused(ctx, THUNK_D(1), "ExAll");
        m68k_write32(ctx, mctl, 0);
        SetIoErr(ERROR_INVALID_LOCK);
        return DOSFALSE;
    }
    /* Unknown types get everything up to ED_OWNER, as before */
    if (type > ED_SIZE64) type = ED_OWNER;
    if (!type) type = 1;
    if (!m68k_read32(ctx, mctl + 4))
        eac->eac_LastKey = 0;
    eac->eac_MatchString = m68k_read32(ctx, mctl + 8) ? (STRPTR)m68k_to_host(ctx, m68k_read32(ctx, mctl + 8)) : NULL;
    eac->eac_MatchFunc = NULL;
    if (!(nbuf = AllocVec(size, MEMF_ANY)))
    {
        SetIoErr(ERROR_NO_FREE_STORE);
        return DOSFALSE;
    }
    more = ExAll(lock, nbuf, size, type, eac);
    err = IoErr();
    p = mbuf;
    for (ed = eac->eac_Entries ? (struct ExAllData *)nbuf : NULL; ed; ed = ed->ed_Next)
    {
        ULONG nl = ed->ed_Name ? strlen((char *)ed->ed_Name) + 1 : 1;
        ULONG cl = (type >= ED_COMMENT && ed->ed_Comment) ? strlen((char *)ed->ed_Comment) + 1 : 0;
        ULONG need = ((recsize[type] + nl + cl) + 3) & ~3;

        if (p + need > mbuf + size)
            break;
        memset(ctx->mem + p, 0, recsize[type]);
        memcpy(ctx->mem + p + recsize[type], ed->ed_Name ? (char *)ed->ed_Name : "", nl);
        m68k_write32(ctx, p + 4, p + recsize[type]);
        if (type >= ED_TYPE)       m68k_write32(ctx, p + 8, (ULONG)ed->ed_Type);
        if (type >= ED_SIZE)       m68k_write32(ctx, p + 12, (ULONG)ed->ed_Size);
        if (type >= ED_PROTECTION) m68k_write32(ctx, p + 16, ed->ed_Prot);
        if (type >= ED_DATE)
        {
            m68k_write32(ctx, p + 20, ed->ed_Days);
            m68k_write32(ctx, p + 24, ed->ed_Mins);
            m68k_write32(ctx, p + 28, ed->ed_Ticks);
        }
        if (type >= ED_COMMENT && cl)
        {
            memcpy(ctx->mem + p + recsize[type] + nl, ed->ed_Comment, cl);
            m68k_write32(ctx, p + 32, p + recsize[type] + nl);
        }
        if (type >= ED_OWNER)
        {
            m68k_write16(ctx, p + 36, ed->ed_OwnerUID);
            m68k_write16(ctx, p + 38, ed->ed_OwnerGID);
        }
        if (type >= ED_SIZE64)
        {
            m68k_write32(ctx, p + 40, (ULONG)(ed->ed_Size64 >> 32));
            m68k_write32(ctx, p + 44, (ULONG)ed->ed_Size64);
        }
        if (prev)
            m68k_write32(ctx, prev, p);
        prev = p;
        p += need;
        n++;
    }
    FreeVec(nbuf);
    m68k_write32(ctx, mctl, n);
    m68k_write32(ctx, mctl + 4, eac->eac_LastKey ? ((ULONG)eac->eac_LastKey | 1) : 0);
    SetIoErr(err);
    return more;
}

static IPTR thunk_dos_ExAllEnd(struct M68KEmuContext *ctx, void *cpu)
{
    struct ExAllControl *eac = exall_control(ctx, THUNK_D(5));
    ULONG size = THUNK_D(3);
    BOOL ok;
    BPTR lock = m68k_lock_read(ctx, THUNK_D(1), &ok);   /* as ExAll */
    APTR nbuf;

    if (eac && !ok)   /* no native call without a lock; the scan still ends */
    {
        m68k_lock_read_refused(ctx, THUNK_D(1), "ExAllEnd");
        m68k_write32(ctx, THUNK_D(5) + 4, 0);
        return 0;
    }
    if (eac && size >= 8 && (nbuf = AllocVec(size, MEMF_ANY)))
    {
        ExAllEnd(lock, nbuf, size, THUNK_D(4), eac);
        FreeVec(nbuf);
        m68k_write32(ctx, THUNK_D(5) + 4, 0);
    }
    return 0;
}

/* ── DOS: Pattern Matching ── */

/* The program's AnchorPath (68k layout) has a native one behind it: the
   program's settings go in before each call, the match comes back after.
   m68k AnchorPath: ap_Base 0, ap_Last 4, ap_BreakBits 8, ap_FoundBreak 12,
   ap_Flags 16, ap_Strlen 18, ap_Info 20, ap_Buf 280. ap_Last (ap_Current)
   is a 68k AChain naming the directory of the match: an_Lock 8, an_Info 12,
   an_Flags 272. */
#define AP_INFO 20
#define AP_BUF  280
#define AN_SIZE 276

static int anchor_slot(struct M68KEmuContext *ctx, ULONG m)
{
    for (int i = 0; i < 16; i++)
        if (ctx->anchors[i].m68k == m && ctx->anchors[i].native)
            return i;
    return -1;
}

static void anchor_in(struct M68KEmuContext *ctx, ULONG m, struct AnchorPath *ap)
{
    ap->ap_BreakBits = m68k_read32(ctx, m + 8);
    ap->ap_Flags = (ap->ap_Flags & ~(APF_DODIR | APF_DODOT | APF_FollowHLinks)) |
                   (ctx->mem[m + 16] & (APF_DODIR | APF_DODOT | APF_FollowHLinks));
}

static void anchor_out(struct M68KEmuContext *ctx, int i, struct AnchorPath *ap)
{
    ULONG m = ctx->anchors[i].m68k, ch = ctx->anchors[i].chain;
    UWORD len = m68k_read16(ctx, m + 18);

    m68k_write32(ctx, m + 12, ap->ap_FoundBreak);
    ctx->mem[m + 16] = ap->ap_Flags;
    fib_to_m68k(ctx, m + AP_INFO, &ap->ap_Info);
    if (len && m68k_in_mem(ctx, m, AP_BUF + (ULONG)len))
    {
        strncpy((char *)ctx->mem + m + AP_BUF, (char *)ap->ap_Buf, len);
        ctx->mem[m + AP_BUF + len - 1] = 0;
    }
    if (ch && ap->ap_Last)
    {
        /* The level's lock is borrowed: MatchNext() or MatchEnd() frees it, and the bridge drops it there */
        m68k_write32(ctx, ch + 8, ap->ap_Last->an_Lock ? m68k_lock_borrowed(ctx, ap->ap_Last->an_Lock) : 0);
        fib_to_m68k(ctx, ch + 12, &ap->ap_Last->an_Info);
        ctx->mem[ch + 272] = ap->ap_Last->an_Flags;
    }
    m68k_write32(ctx, m + 0, ap->ap_Base ? ch : 0);
    m68k_write32(ctx, m + 4, ap->ap_Last ? ch : 0);
}

static void anchor_free(struct M68KEmuContext *ctx, int i)
{
    UWORD len = m68k_read16(ctx, ctx->anchors[i].m68k + 18);

    FreeVec(ctx->anchors[i].native);
    if (ctx->anchors[i].chain)
        M68KEmu_HeapFree(ctx, ctx->anchors[i].chain, AN_SIZE);
    ctx->anchors[i].native = NULL;
    ctx->anchors[i].m68k = 0;
    ctx->anchors[i].chain = 0;
    (void)len;
}

/* dos -822: MatchFirst(D1=pattern, D2=anchor) */
/* MatchEnd frees every an_Lock of the chain natively (DOS duplicates
   them, MATCHFUNCS_NO_DUPLOCK is 0): their handles go first. A handle
   the program owns for the same lock (a handler that shares one lock
   structure) is the program's and stays */
static void anchor_locks_dropped(struct M68KEmuContext *ctx, struct AnchorPath *ap)
{
    struct AChain *ac;

    for (ac = ap ? ap->ap_Base : NULL; ac; ac = ac->an_Child)
        if (ac->an_Lock)
            m68k_lock_native_freed(ctx, ac->an_Lock);
}

static IPTR thunk_dos_MatchFirst(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_D(2), pat = THUNK_D(1);
    struct AnchorPath *ap;
    UWORD len;
    LONG r;
    int i;

    if (!m68k_in_mem(ctx, m, AP_BUF) || !pat || pat >= ctx->mem_size)
        return ERROR_REQUIRED_ARG_MISSING;
    if ((i = anchor_slot(ctx, m)) >= 0)
    {
        anchor_locks_dropped(ctx, ctx->anchors[i].native);
        MatchEnd(ctx->anchors[i].native);
        anchor_free(ctx, i);
    }
    for (i = 0; i < 16 && ctx->anchors[i].native; i++)
        ;
    len = m68k_read16(ctx, m + 18);
    if (i == 16 || !(ap = AllocVec(sizeof(*ap) + len, MEMF_CLEAR)))
        return ERROR_NO_FREE_STORE;
    ap->ap_Strlen = len;
    anchor_in(ctx, m, ap);
    ctx->anchors[i].m68k = m;
    ctx->anchors[i].native = ap;
    if ((ctx->anchors[i].chain = M68KEmu_HeapAlloc(ctx, AN_SIZE, 0)))
        memset(ctx->mem + ctx->anchors[i].chain, 0, AN_SIZE);
    r = MatchFirst((CONST_STRPTR)m68k_to_host(ctx, pat), ap);
    anchor_out(ctx, i, ap);
    return r;
}

/* dos -828: MatchNext(D1=anchor) */
/* Native MatchNext frees the lock of a level it finishes (matchnext.c,
   in a node still linked or one it unlinks) before MatchEnd sees it: each
   lock of the chain before the step that is no longer in it afterwards
   loses its handle, unless the program owns it; a lock still in the
   chain keeps it. Levels past the first ANCHOR_MAX_LEVELS are not
   followed. */
#define ANCHOR_MAX_LEVELS 64
static void anchor_locks_retired(struct M68KEmuContext *ctx, struct AnchorPath *ap, const BPTR *was, int n)
{
    struct AChain *ac;
    int k;

    for (k = 0; k < n; k++)
    {
        BOOL live = FALSE;

        for (ac = ap->ap_Base; ac && !live; ac = ac->an_Child)
            if (ac->an_Lock == was[k])
                live = TRUE;
        if (!live)
            m68k_lock_native_freed(ctx, was[k]);
    }
}

static IPTR thunk_dos_MatchNext(struct M68KEmuContext *ctx, void *cpu)
{
    int i = anchor_slot(ctx, THUNK_D(1));
    struct AnchorPath *ap;
    struct AChain *ac;
    BPTR was[ANCHOR_MAX_LEVELS];
    int n = 0;
    LONG r;

    if (i < 0)
        return ERROR_NO_MORE_ENTRIES;
    ap = ctx->anchors[i].native;
    anchor_in(ctx, ctx->anchors[i].m68k, ap);
    for (ac = ap->ap_Base; ac && n < ANCHOR_MAX_LEVELS; ac = ac->an_Child)   /* the locks before the step */
        if (ac->an_Lock)
            was[n++] = ac->an_Lock;
    r = MatchNext(ap);
    anchor_locks_retired(ctx, ap, was, n);
    anchor_out(ctx, i, ap);
    return r;
}

/* dos -834: MatchEnd(D1=anchor) */
static IPTR thunk_dos_MatchEnd(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_D(1);
    int i = anchor_slot(ctx, m);

    if (i >= 0)
    {
        anchor_locks_dropped(ctx, ctx->anchors[i].native);
        MatchEnd(ctx->anchors[i].native);
        anchor_free(ctx, i);
        m68k_write32(ctx, m + 0, 0);
        m68k_write32(ctx, m + 4, 0);
    }
    return 0;
}

/* ── DOS: Object Alloc ── */

static IPTR thunk_dos_AllocDosObject(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG type = THUNK_D(1);
    struct TagItem *tags = m68k_to_native_taglist(ctx, THUNK_D(2));
    APTR obj = AllocDosObject(type, tags);
    if (tags) FreeVec(tags);
    if (!obj) return 0;
    if (type == DOS_FIB) return shadow_create_by_name(ctx, "FileInfoBlock", obj);
    if (type == DOS_RDARGS)
    {
        ULONG m = shadow_create_by_name(ctx, "RDArgs", obj);
        if (!m)
        {
            FreeDosObject(type, obj);
            SetIoErr(ERROR_NO_FREE_STORE);
        }
        return m;
    }
    if (type == DOS_EXALLCONTROL)
    {
        FreeDosObject(DOS_EXALLCONTROL, obj);
        return exall_control_new(ctx);
    }
    return m68k_native_out(ctx, obj);
}

/* An object, packet or port that native DOS may be given: a native object
   the program holds as a handle or as a 68k copy. NULL for anything in the
   program's own memory, whose 68k layout native DOS cannot read. */
static APTR dos_native_object(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!addr || (addr < ctx->mem_size && !shadow_lookup(ctx, addr)))
        return NULL;
    return m68k_to_host_or_shadow(ctx, addr);
}

/* a FileInfoBlock from AllocDosObject is a shadow: free the native one and its 68k copy */
static IPTR thunk_dos_FreeDosObject(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG type = THUNK_D(1), m = THUNK_D(2);
    APTR obj;

    if (type == DOS_RDARGS)
    {
        rda_free_object(ctx, m);
        return 0;
    }
    if (type == DOS_FIB && m && (obj = shadow_lookup(ctx, m)))
    {
        FreeDosObject(DOS_FIB, obj);
        shadow_destroy(ctx, shadow_find_layout("FileInfoBlock"), m);
        return 0;
    }
    if (type == DOS_FIB)
        return 0;
    if (type == DOS_EXALLCONTROL)
    {
        if ((obj = exall_control(ctx, m)))
        {
            FreeDosObject(DOS_EXALLCONTROL, obj);
            shadow_remove(ctx, m);
            M68KEmu_HeapFree(ctx, m, 16);
        }
        return 0;
    }
    if (!(obj = dos_native_object(ctx, m)))
    {
        if (m)
            m68k_log(ctx, "%s: FreeDosObject of type %lu with an object in the program's memory is not supported yet",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)type);
        return 0;
    }
    FreeDosObject(type, obj);
    return 0;
}

/* ── DOS: Execution ── */

static IPTR thunk_dos_Execute(struct M68KEmuContext *ctx, void *cpu)
{
    return Execute((CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1)),
                   m68k_fh_in(ctx, THUNK_D(2), "Execute"),
                   m68k_fh_in(ctx, THUNK_D(3), "Execute"));
}

static IPTR thunk_dos_SystemTagList(struct M68KEmuContext *ctx, void *cpu)
{
    CONST_STRPTR cmd = (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1));
    struct TagItem *tags = m68k_to_native_taglist(ctx, THUNK_D(2));
    struct TagItem *cd;
    BPTR dir_b;
    LONG rc, witness = -1;   /* SystemTagList writes the shell's task number only once the shell runs */
    ULONG p = THUNK_D(2), caller_cli = 0, guard = 0, items = 0;
    BOOL cli_seen = FALSE;

    if (!tags)
        return SystemTagList(cmd, NULL);
    cd = FindTagItem(NP_CurrentDir, tags);
    dir_b = cd ? (BPTR)cd->ti_Data : BNULL;
    while (p && items < 256 && guard++ < 2048)   /* follow the same items as m68k_to_native_taglist */
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);

        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == TAG_IGNORE) { p += 8; continue; }
        /* The native shell would call this code on exit, possibly
           after SystemTagList has returned. Keep the rest of the list. */
        if (tag == NP_ExitCode || tag == NP_ExitData)
        {
            tags[items].ti_Tag = TAG_IGNORE;
            tags[items].ti_Data = 0;
        }
        if (tag == SYS_CliNumPtr && !cli_seen)
        {
            caller_cli = v;
            cli_seen = TRUE;
        }
        if ((tag == SYS_Input || tag == SYS_Output || tag == SYS_Error ||
             tag == SYS_ScriptInput) && v != SYS_DupStream)
            tags[items].ti_Data = (IPTR)m68k_fh_in(ctx, v, "SystemTagList");
        if (tag == NP_ConsoleTask && m68k_fh_port(ctx, v))   /* the shell's pr_ConsoleTask */
            tags[items].ti_Data = (IPTR)m68k_port_in(ctx, v);
        items++;
        p += 8;
    }
    {
        struct TagItem wrap[2] = { { SYS_CliNumPtr, (IPTR)&witness }, { TAG_MORE, (IPTR)tags } };

        rc = SystemTagList(cmd, wrap);
    }
    if (witness != -1)   /* the shell ran: it took NP_CurrentDir, and the program gets its task number in its own byte order */
    {
        if (caller_cli && m68k_in_mem(ctx, caller_cli, 4))
            m68k_write32(ctx, caller_cli, (ULONG)witness);
        if (dir_b)
            m68k_bptr_drop_native(ctx, dir_b);
    }
    FreeVec(tags);
    return rc;
}

/* Only a recorded DOS seglist or an opaque DOS handle may cross into
   native DOS. Native RunCommand dispatches tracked 68k hunks via RunHunk. */
static BPTR dos_seglist_in(struct M68KEmuContext *ctx, ULONG v)
{
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 &&
        !((v - M68KEMU_HANDLE_BASE) & 3))
        return m68k_bptr_in(ctx, v);
    return M68KEmu_SegListNative(ctx, v);
}

/* dos -504: RunCommand(D1=seglist, D2=stack, D3=args, D4=length) */
static IPTR thunk_dos_RunCommand(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG v = THUNK_D(1);
    BPTR seg = dos_seglist_in(ctx, v);

    if (!seg)
    {
        if (!ctx->seglist_said)
        {
            ctx->seglist_said = TRUE;
            m68k_log(ctx, "RunCommand(%08lx): no DOS seglist for guest BPTR", (unsigned long)v);
        }
        SetIoErr(ERROR_OBJECT_WRONG_TYPE);
        return (IPTR)-1;
    }
    return RunCommand(seg, THUNK_D(2), (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(3)), THUNK_D(4));
}

/* dos -774: AddSegment(D1=name, D2=seglist, D3=type) */
static IPTR thunk_dos_AddSegment_m(struct M68KEmuContext *ctx, void *cpu)
{
    CONST_STRPTR name = (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1));
    ULONG v = THUNK_D(2);
    BPTR seg = dos_seglist_in(ctx, v);
    struct M68KGuestSeg rec;

    if (!name || !seg)
    {
        SetIoErr(ERROR_OBJECT_WRONG_TYPE);
        return FALSE;
    }
    if (!AddSegment(name, seg, (LONG)THUNK_D(3)))
        return FALSE;

    /* DOS keeps the original. The guest copy and its record can go. */
    if (M68KEmu_SegListTake(ctx, v, &rec))
    {
        rec.native = BNULL;
        M68KEmu_SegListFreeOwned(ctx, &rec);
    }
    return TRUE;
}

/* dos -558 SetCurrentDirName, -570 SetProgramName, -582 SetPrompt (D1=name):
   a NULL name reads as the empty string, as address 0 does on an Amiga */
static CONST_STRPTR name_arg(struct M68KEmuContext *ctx, ULONG a)
{
    return (a && a < ctx->mem_size) ? (CONST_STRPTR)(ctx->mem + a) : (CONST_STRPTR)"";
}
static IPTR thunk_dos_SetCurrentDirName_m(struct M68KEmuContext *ctx, void *cpu) { return SetCurrentDirName(name_arg(ctx, THUNK_D(1))); }
static IPTR thunk_dos_SetProgramName_m(struct M68KEmuContext *ctx, void *cpu)    { return SetProgramName(name_arg(ctx, THUNK_D(1))); }
static IPTR thunk_dos_SetPrompt_m(struct M68KEmuContext *ctx, void *cpu)         { return SetPrompt(name_arg(ctx, THUNK_D(1))); }

/* dos -144: Exit(D1=returnCode): the calling task of the program ends; the
   native Exit() would end the emulator's process inside this call */
static IPTR thunk_dos_Exit_m(struct M68KEmuContext *ctx, void *cpu)
{
    M68KEmu_StopCpu(ctx, cpu);
    return THUNK_D(1);
}

/* dos -198: Delay(D1=ticks): the program's other tasks run meanwhile */
static IPTR thunk_dos_Delay_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG ticks = THUNK_D(1);

    m68k_window_flags_in(ctx);
    m68k_delay_ticks(ctx, ticks);
    idcmp_publish(ctx);
    return 0;
}

/* ── DOS: CLI Init ── */

static IPTR thunk_dos_CliInitNewcli(struct M68KEmuContext *ctx, void *cpu)
{
    return CliInitNewcli((struct DosPacket *)THUNK_PTR(0));
}

static IPTR thunk_dos_CliInitRun(struct M68KEmuContext *ctx, void *cpu)
{
    return CliInitRun((struct DosPacket *)THUNK_PTR(0));
}

/* ── DOS: Segments ── */

/* dos -150: LoadSeg(D1=name). A 68k hunk file comes back as a seglist
   in the program's memory (M68KEmu_SegListOut), which the program can walk
   and whose code it can run; a native one as a handle, as before. */
static IPTR thunk_dos_LoadSeg(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG seg;

    seg = M68KEmu_SegListOut(ctx, LoadSeg((CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1))));
    if (ctx->trace_end || ctx->trace_calls)
        bug("[m68kemu] LoadSeg '%s' -> %08lx\n", THUNK_D(1) ? (char *)m68k_to_host(ctx, THUNK_D(1)) : "", (unsigned long)seg);
    return (IPTR)seg;
}

/* -156: UnLoadSeg(D1=seglist). A copy LoadSeg() or NewLoadSeg() made for the
   program goes back to the program's heap by its record. A live handle goes
   to native dos, and its slot goes. A BPTR below the handle range with its
   link in the program's memory may be a 68k library's segList, passed in A0
   to its init function and returned from Expunge, or the program's own.
   Native dos would walk its hunks as a native segList and FreeMem() parts
   of the program's memory, so the image stays with m68kemu. Other nonzero
   values are refused with an Error entry. */
static IPTR thunk_dos_UnLoadSeg(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG v = THUNK_D(1);
    BPTR seg;
    BOOL r;

    if (!v)
        return 0;
    if (M68KEmu_SegListRelease(ctx, v))
        return DOSTRUE;
    if (v < M68KEMU_HANDLE_BASE || v >= M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 || ((v - M68KEMU_HANDLE_BASE) & 3)
        || !(seg = m68k_bptr_in(ctx, v)))
    {
        /* Bound the BPTR before shifting it into a 32-bit byte address. */
        if (v < M68KEMU_HANDLE_BASE && v <= 0x3fffffffUL && m68k_in_mem(ctx, v << 2, 4))
            m68k_log_info(ctx, "%s: UnLoadSeg of a segList in the program's memory: left to m68kemu",
                          ctx->program_name[0] ? ctx->program_name : "68k program");
        else
            m68k_log(ctx, "%s: UnLoadSeg of %08lx: not a segList the program holds",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)v);
        return 0;
    }
    r = UnLoadSeg(seg);
    m68k_bptr_drop(ctx, v);
    return r ? DOSTRUE : 0;
}

static IPTR thunk_dos_NewLoadSeg(struct M68KEmuContext *ctx, void *cpu)
{
    CONST_STRPTR file = (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1));
    struct TagItem *tags = m68k_to_native_taglist(ctx, THUNK_D(2));
    BPTR seg = NewLoadSeg(file, tags);
    if (tags) FreeVec(tags);
    return (IPTR)M68KEmu_SegListOut(ctx, seg);   /* as LoadSeg */
}

/* ── DOS: Packets ── */

/* dos -240: DoPkt(D1=port, D2=action, D3-D7=args): the arguments name
   structures in the program's memory, so each action is translated; those
   with a dos call of their own go through it */
static IPTR thunk_dos_DoPkt(struct M68KEmuContext *ctx, void *cpu)
{
    struct MsgPort *port = THUNK_D(1) ? (struct MsgPort *)shadow_lookup(ctx, THUNK_D(1)) : NULL;
    ULONG action = THUNK_D(2), a1 = THUNK_D(3), a2 = THUNK_D(4), a3 = THUNK_D(5);
    LONG r = 0;

    switch (action)
    {
    case ACTION_DISK_INFO:
    case ACTION_INFO:
    {
        ULONG mi = (action == ACTION_INFO ? a2 : a1) << 2;
        struct InfoData *id;
        if (!m68k_in_mem(ctx, mi, 36) || !(id = AllocMem(sizeof(*id), MEMF_CLEAR)))
            break;
        if (action == ACTION_INFO)
            r = Info(m68k_bptr_in(ctx, a1), id);
        else if (port)
            r = DoPkt(port, ACTION_DISK_INFO, (SIPTR)MKBADDR(id), 0, 0, 0, 0);
        if (r)
            infodata_out(ctx, mi, id);
        FreeMem(id, sizeof(*id));
        return r;
    }
    case ACTION_LOCATE_OBJECT:
    {
        ULONG bs = a2 << 2;
        char name[256];
        BPTR old, l;
        if (!m68k_in_mem(ctx, bs, 1) || !m68k_in_mem(ctx, bs, 1 + ctx->mem[bs]))
            break;
        memcpy(name, ctx->mem + bs + 1, ctx->mem[bs]);
        name[ctx->mem[bs]] = 0;
        old = CurrentDir(m68k_bptr_in(ctx, a1));
        l = Lock((STRPTR)name, a3 == EXCLUSIVE_LOCK ? EXCLUSIVE_LOCK : SHARED_LOCK);
        CurrentDir(old);
        return l ? m68k_lock_out(ctx, l) : 0;
    }
    case ACTION_FREE_LOCK:
    {
        BOOL ok;
        BPTR l = m68k_lock_in(ctx, a1, &ok);   /* as UnLock */

        if (!ok)
        {
            m68k_lock_refused(ctx, a1, "ACTION_FREE_LOCK");
            return DOSFALSE;
        }
        m68k_curdir_before_free(ctx, l, a1);
        UnLock(l);
        m68k_lock_release(ctx, a1);   /* released as by UnLock */
        return DOSTRUE;
    }
    case ACTION_COPY_DIR:
    {
        BPTR l = DupLock(m68k_bptr_in(ctx, a1));
        return l ? m68k_lock_out(ctx, l) : 0;
    }
    case ACTION_PARENT:
    {
        BPTR l = ParentDir(m68k_bptr_in(ctx, a1));
        return l ? m68k_lock_out(ctx, l) : 0;
    }
    case ACTION_SAME_LOCK:
        return SameLock(m68k_bptr_in(ctx, a1), m68k_bptr_in(ctx, a2)) == LOCK_SAME ? DOSTRUE : DOSFALSE;
    case ACTION_EXAMINE_OBJECT:
    case ACTION_EXAMINE_NEXT:
    {
        ULONG mf = a2 << 2;
        struct FileInfoBlock *fib;
        if (!m68k_in_mem(ctx, mf, 260) || !(fib = fib_native(ctx, mf)))
            break;
        r = action == ACTION_EXAMINE_OBJECT ? Examine(m68k_bptr_in(ctx, a1), fib) : ExNext(m68k_bptr_in(ctx, a1), fib);
        if (r)
            fib_to_m68k(ctx, mf, fib);
        return r;
    }
    case ACTION_IS_FILESYSTEM:
        return port ? DoPkt(port, ACTION_IS_FILESYSTEM, 0, 0, 0, 0, 0) : DOSFALSE;
    case ACTION_CURRENT_VOLUME:
    {
        BPTR v = port ? (BPTR)DoPkt(port, ACTION_CURRENT_VOLUME, 0, 0, 0, 0, 0) : BNULL;
        return v ? m68k_doslist_out(ctx, (struct DosList *)BADDR(v)) >> 2 : 0;
    }
    }
    if (ctx->trace_calls || ctx->trace_end)
        bug("[m68kemu] DoPkt action %lu is not translated\n", (unsigned long)action);
    SetIoErr(ERROR_ACTION_NOT_KNOWN);
    return r;
}

/* dos -642: GetDeviceProc(D1=name, D2=dp): a DevProc in 68k layout,
   dvp_Port the handler's port, dvp_Lock a lock the program can pass on */
#define SHADOW_DEVPROC 36
static IPTR thunk_dos_GetDeviceProc_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mprev = THUNK_D(2), m;
    struct DevProc *prev = NULL, *dp;

    for (UWORD i = 0; mprev && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mprev && ctx->shadow_map[i].type == SHADOW_DEVPROC)
            prev = ctx->shadow_map[i].native_ptr;
    if (prev && (prev->dvp_Flags & DVPF_UNLOCK) && prev->dvp_Lock)   /* GetDeviceProc frees prev's own lock */
        m68k_lock_native_freed(ctx, prev->dvp_Lock);
    dp = GetDeviceProc(THUNK_D(1) ? (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1)) : (CONST_STRPTR)"", prev);
    if (prev)
    {
        shadow_remove(ctx, mprev);
        M68KEmu_HeapFree(ctx, mprev, 16);
    }
    if (!dp || !(m = M68KEmu_HeapAlloc(ctx, 16, 0)))
        return 0;
    m68k_write32(ctx, m, dp->dvp_Port ? shadow_create_by_name(ctx, "MsgPort", dp->dvp_Port) : 0);
    /* A lock the DevProc made for itself lives until FreeDeviceProc()
       or the next GetDeviceProc() frees it (dropped there): borrowed;
       so is PROGDIR:'s, the program directory (tracked via SetProgramDir()).
       An assign's lock lives as long as the assign, which m68kemu does not
       see end: no lock known */
    m68k_write32(ctx, m + 4, !dp->dvp_Lock ? 0 : ((dp->dvp_Flags & DVPF_UNLOCK) || (dp->dvp_Lock == GetProgramDir() && dp->dvp_Lock != m68k_ts(ctx)->home_borrowed)) ? m68k_lock_borrowed(ctx, dp->dvp_Lock) : m68k_bptr_out(ctx, dp->dvp_Lock));
    m68k_write32(ctx, m + 8, dp->dvp_Flags);
    m68k_write32(ctx, m + 12, dp->dvp_DevNode ? m68k_doslist_out(ctx, dp->dvp_DevNode) : 0);
    shadow_register(ctx, m, dp, SHADOW_DEVPROC);
    return m;
}

/* dos -648: FreeDeviceProc(D1=dp) */
static IPTR thunk_dos_FreeDeviceProc_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_D(1);

    for (UWORD i = 0; m && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m && ctx->shadow_map[i].type == SHADOW_DEVPROC)
        {
            struct DevProc *dp = ctx->shadow_map[i].native_ptr;
            if ((dp->dvp_Flags & DVPF_UNLOCK) && dp->dvp_Lock)   /* only its own lock goes, never a shared process lock */
                m68k_lock_native_freed(ctx, dp->dvp_Lock);
            FreeDeviceProc(dp);
            shadow_remove(ctx, m);
            M68KEmu_HeapFree(ctx, m, 16);
            break;
        }
    return 0;
}

/* pr_ConsoleTask (which 0) and pr_FileSystemTask (which 1) of this
   process as native returns them. The native port that went in place of
   an fh_Type port is that port again, as on native, without reading the
   native port: its handler may have ended with the file. Any other port
   is a copy. Each process has its own pair, as its own fields. */
static IPTR dos_handler_out(struct M68KEmuContext *ctx, int which, struct MsgPort *native)
{
    struct M68KTaskState *ts = m68k_ts(ctx);

    if (!native)
        return 0;
    if (ts->handler_port[which] && native == ts->handler_native[which])
        return ts->handler_port[which];
    return shadow_create_by_name(ctx, "MsgPort", native);
}

static IPTR dos_handler_set(struct M68KEmuContext *ctx, int which, ULONG port)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct MsgPort *native, *old;
    IPTR ret;

    /* The value this process already has, given back (often after its
       file was closed): the native port it stands for stays, as it would
       on native, even when the file that gave it has ended. Such a port
       is not given to a new Open() meanwhile (m68k_port_remembered()). */
    if (port && port == ts->handler_port[which] &&
        (which ? GetFileSysTask() : GetConsoleTask()) == ts->handler_native[which])
        return port;
    native = m68k_port_in(ctx, port);
    old = which ? SetFileSysTask(native) : SetConsoleTask(native);
    ret = dos_handler_out(ctx, which, old);
    ts->handler_port[which] = native && m68k_fh_port(ctx, port) ? port : 0;
    ts->handler_native[which] = ts->handler_port[which] ? native : NULL;
    return ret;
}

/* -510: GetConsoleTask() */
static IPTR thunk_dos_GetConsoleTask_m(struct M68KEmuContext *ctx, void *cpu)
{
    return dos_handler_out(ctx, 0, GetConsoleTask());
}

/* -516: SetConsoleTask(D1=handler) */
static IPTR thunk_dos_SetConsoleTask_m(struct M68KEmuContext *ctx, void *cpu)
{
    return dos_handler_set(ctx, 0, THUNK_D(1));
}

/* -522: GetFileSysTask() */
static IPTR thunk_dos_GetFileSysTask_m(struct M68KEmuContext *ctx, void *cpu)
{
    return dos_handler_out(ctx, 1, GetFileSysTask());
}

/* -528: SetFileSysTask(D1=task) */
static IPTR thunk_dos_SetFileSysTask_m(struct M68KEmuContext *ctx, void *cpu)
{
    return dos_handler_set(ctx, 1, THUNK_D(1));
}

/* -480: ErrorReport(D1=code, D2=type, D3=arg1, D4=device): native reads
   what arg1 points to for REPORT_STREAM (fh_Type), REPORT_LOCK
   (fl_Task), REPORT_VOLUME (the DosList) and REPORT_INSERT (the name),
   so those go as native objects, or 0. Other types are not read. */
static IPTR thunk_dos_ErrorReport_m(struct M68KEmuContext *ctx, void *cpu)
{
    LONG type = (LONG)THUNK_D(2);
    ULONG v = THUNK_D(3);
    IPTR arg1 = v;
    BOOL ok;

    if (type == REPORT_STREAM)
        arg1 = (IPTR)m68k_fh_in(ctx, v, "ErrorReport");
    else if (type == REPORT_LOCK && v)
    {
        arg1 = (IPTR)m68k_lock_read(ctx, v, &ok);
        if (!ok)
            m68k_lock_read_refused(ctx, v, "ErrorReport");
    }
    /* native reads dl_Name and dl_Task of the volume node: only a copy
       of one the program was given stands for a native one */
    else if (type == REPORT_VOLUME)
        arg1 = (IPTR)m68k_doslist_copy_in(ctx, v);
    /* the volume name string; REPORT_TASK and other types are not read */
    else if (type == REPORT_INSERT)
        arg1 = (IPTR)m68k_to_host(ctx, v);
    return (IPTR)ErrorReport((LONG)THUNK_D(1), type, arg1, m68k_port_in(ctx, THUNK_D(4)));
}

/* -246: SendPkt(D1=packet, D2=port, D3=replyport): a native packet goes
   to native SendPkt(), one in program memory to m68k_sendpkt_program() */
static IPTR thunk_dos_SendPkt(struct M68KEmuContext *ctx, void *cpu)
{
    struct DosPacket *dp = (struct DosPacket *)dos_native_object(ctx, THUNK_D(1));
    struct MsgPort *port = (struct MsgPort *)dos_native_object(ctx, THUNK_D(2));
    struct MsgPort *reply = (struct MsgPort *)dos_native_object(ctx, THUNK_D(3));

    if (!dp)
    {
        if (m68k_sendpkt_program(ctx, THUNK_D(1), THUNK_D(2), THUNK_D(3)))
            return 0;
        if (msgport_is_embedded_proc_port(ctx, THUNK_D(2)) ||
            msgport_is_embedded_proc_port(ctx, THUNK_D(3)))
            m68k_log(ctx, "%s: SendPkt refused: a process's pr_MsgPort is not served as a "
                     "SendPkt port yet", ctx->program_name[0] ? ctx->program_name : "68k program");
        else
            m68k_log(ctx, "%s: SendPkt refused: a packet, message or port that is not valid, "
                     "or a native port the program did not make",
                     ctx->program_name[0] ? ctx->program_name : "68k program");
        return 0;
    }
    if (!port || !reply)
    {
        m68k_log(ctx, "%s: SendPkt refused: a native packet with a port that is not native",
                 ctx->program_name[0] ? ctx->program_name : "68k program");
        return 0;
    }
    m68k_port_twin_pin(ctx, port);
    m68k_port_twin_pin(ctx, reply);
    SendPkt(dp, port, reply);
    return 0;
}

static IPTR thunk_dos_WaitPkt(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_native_out(ctx, WaitPkt());
}

/* -258: ReplyPkt(D1=packet, D2=result1, D3=result2) */
static IPTR thunk_dos_ReplyPkt(struct M68KEmuContext *ctx, void *cpu)
{
    struct DosPacket *dp = (struct DosPacket *)dos_native_object(ctx, THUNK_D(1));

    if (!dp)
    {
        m68k_log(ctx, "%s: ReplyPkt of a packet in the program's memory is not supported yet",
                 ctx->program_name[0] ? ctx->program_name : "68k program");
        return 0;
    }
    ReplyPkt(dp, (SIPTR)(LONG)THUNK_D(2), (LONG)THUNK_D(3));
    return 0;
}

/* ── DOS: Formatting ── */

static IPTR thunk_dos_VPrintf(struct M68KEmuContext *ctx, void *cpu)
{
    const char *fmt = (const char *)m68k_to_host(ctx, THUNK_D(1));
    if (!fmt) return -1;
    ULONG size;
    APTR args = m68k_to_native_fmt_stream(ctx, fmt, THUNK_D(2), &size);
    LONG ret = VPrintf(fmt, (RAWARG)args);
    if (args) FreeMem(args, size);
    return (IPTR)ret;
}

static IPTR thunk_dos_VFPrintf(struct M68KEmuContext *ctx, void *cpu)
{
    const char *fmt = (const char *)m68k_to_host(ctx, THUNK_D(2));
    if (!fmt) return -1;
    ULONG size;
    APTR args = m68k_to_native_fmt_stream(ctx, fmt, THUNK_D(3), &size);
    LONG ret = VFPrintf(m68k_fh_in(ctx, THUNK_D(1), "VFPrintf"), fmt, (RAWARG)args);
    if (args) FreeMem(args, size);
    return (IPTR)ret;
}

static IPTR thunk_dos_VFWritef(struct M68KEmuContext *ctx, void *cpu)
{
    const char *fmt = (const char *)m68k_to_host(ctx, THUNK_D(2));
    if (!fmt) return 0;
    ULONG size;
    APTR args = m68k_to_native_fmt_stream(ctx, fmt, THUNK_D(3), &size);
    VFWritef(m68k_fh_in(ctx, THUNK_D(1), "VFWritef"), fmt, (RAWARG)args);
    if (args) FreeMem(args, size);
    return 0;
}


/* struct DateTime: dat_Stamp (3 longs), dat_Format, dat_Flags, then the
   day, date and time string pointers (68k buffers of LEN_DATSTRING) */
static void datetime_in(struct M68KEmuContext *ctx, ULONG md, struct DateTime *dt,
                        char str[3][LEN_DATSTRING], BOOL strings_in)
{
    int i;

    memset(dt, 0, sizeof(*dt));
    dt->dat_Stamp.ds_Days   = (LONG)m68k_read32(ctx, md);
    dt->dat_Stamp.ds_Minute = (LONG)m68k_read32(ctx, md + 4);
    dt->dat_Stamp.ds_Tick   = (LONG)m68k_read32(ctx, md + 8);
    dt->dat_Format = ctx->mem[md + 12];
    dt->dat_Flags  = ctx->mem[md + 13];
    for (i = 0; i < 3; i++)
    {
        ULONG ms = m68k_read32(ctx, md + 14 + i * 4);

        str[i][0] = 0;
        if (strings_in && m68k_in_mem(ctx, ms, LEN_DATSTRING))
        {
            strncpy(str[i], (const char *)ctx->mem + ms, LEN_DATSTRING - 1);
            str[i][LEN_DATSTRING - 1] = 0;
        }
    }
    dt->dat_StrDay  = m68k_read32(ctx, md + 14) ? (STRPTR)str[0] : NULL;
    dt->dat_StrDate = m68k_read32(ctx, md + 18) ? (STRPTR)str[1] : NULL;
    dt->dat_StrTime = m68k_read32(ctx, md + 22) ? (STRPTR)str[2] : NULL;
}

/* dos -192: DateStamp(D1=date): the three longs in 68k order */
static IPTR thunk_dos_DateStamp_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG md = THUNK_D(1);
    struct DateStamp ds;

    if (!md)
        return 0;
    DateStamp(&ds);
    m68k_write32(ctx, md,     ds.ds_Days);
    m68k_write32(ctx, md + 4, ds.ds_Minute);
    m68k_write32(ctx, md + 8, ds.ds_Tick);
    return md;
}

static void datestamp_in(struct M68KEmuContext *ctx, ULONG md, struct DateStamp *ds)
{
    ds->ds_Days   = (LONG)m68k_read32(ctx, md);
    ds->ds_Minute = (LONG)m68k_read32(ctx, md + 4);
    ds->ds_Tick   = (LONG)m68k_read32(ctx, md + 8);
}

/* dos -738: CompareDates(D1=date1, D2=date2) */
static IPTR thunk_dos_CompareDates_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct DateStamp a, b;

    if (!THUNK_D(1) || !THUNK_D(2))
        return 0;
    datestamp_in(ctx, THUNK_D(1), &a);
    datestamp_in(ctx, THUNK_D(2), &b);
    return (IPTR)(LONG)CompareDates(&a, &b);
}

/* dos -396: SetFileDate(D1=name, D2=date) */
static IPTR thunk_dos_SetFileDate_m(struct M68KEmuContext *ctx, void *cpu)
{
    CONST_STRPTR name = (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1));
    struct DateStamp ds;

    if (!name || !THUNK_D(2))
        return 0;
    datestamp_in(ctx, THUNK_D(2), &ds);
    return SetFileDate(name, &ds);
}

/* dos -744: DateToStr(D1=datetime) */
static IPTR thunk_dos_DateToStr_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG md = THUNK_D(1);
    struct DateTime dt;
    char str[3][LEN_DATSTRING];
    LONG r;
    int i;

    if (!md)
        return 0;
    datetime_in(ctx, md, &dt, str, FALSE);
    r = DateToStr(&dt);
    for (i = 0; i < 3; i++)
    {
        ULONG ms = m68k_read32(ctx, md + 14 + i * 4);
        if (m68k_in_mem(ctx, ms, LEN_DATSTRING))
            memcpy(ctx->mem + ms, str[i], strnlen(str[i], LEN_DATSTRING - 1) + 1);
    }
    return r;
}

/* dos -750: StrToDate(D1=datetime) */
static IPTR thunk_dos_StrToDate_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG md = THUNK_D(1);
    struct DateTime dt;
    char str[3][LEN_DATSTRING];
    LONG r;

    if (!md)
        return 0;
    datetime_in(ctx, md, &dt, str, TRUE);
    r = StrToDate(&dt);
    if (r)
    {
        m68k_write32(ctx, md,     dt.dat_Stamp.ds_Days);
        m68k_write32(ctx, md + 4, dt.dat_Stamp.ds_Minute);
        m68k_write32(ctx, md + 8, dt.dat_Stamp.ds_Tick);
    }
    return r;
}

/* No ScanVarsMsg can be delivered. Return the empty scan result. */
static IPTR thunk_dos_ScanVars_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_dos[] = {
    { 1014, thunk_dos_ScanVars_m },
    { 534, thunk_dos_GetArgStr_m },
    { 540, thunk_dos_SetArgStr_m },
    { 546, thunk_dos_FindCliProc_m },
    { 294, thunk_dos_SelectInput_m },
    { 300, thunk_dos_SelectOutput_m },
    { 192, thunk_dos_DateStamp_m },
    { 816, thunk_dos_StrToLong_m },
    { 738, thunk_dos_CompareDates_m },
    { 396, thunk_dos_SetFileDate_m },
    { 390, thunk_dos_ExamineFH_m },
    { 690, thunk_dos_NextDosEntry_m },
    { 114, thunk_dos_Info_m },
    { 684, thunk_dos_FindDosEntry_m },
    { 744, thunk_dos_DateToStr_m },
    { 750, thunk_dos_StrToDate_m },
    { 108, thunk_dos_ExNext },
    { 432, thunk_dos_ExAll },
    { 444, thunk_dos_MakeLink_m },
    { 990, thunk_dos_ExAllEnd },
    { 822, thunk_dos_MatchFirst },
    { 828, thunk_dos_MatchNext },
    { 834, thunk_dos_MatchEnd },
    { 228, thunk_dos_AllocDosObject },
    { 234, thunk_dos_FreeDosObject },
    { 888, thunk_dos_StartNotify_m },
    { 894, thunk_dos_EndNotify_m },
    { 222, thunk_dos_Execute },
    { 606, thunk_dos_SystemTagList },
    { 504, thunk_dos_RunCommand },
    { 498, m68k_dos_CreateNewProc },
    { 198, thunk_dos_Delay_m },
    { 144, thunk_dos_Exit_m },
    { 558, thunk_dos_SetCurrentDirName_m },
    { 570, thunk_dos_SetProgramName_m },
    { 582, thunk_dos_SetPrompt_m },
    { 492, m68k_dos_Cli },
    { 138, m68k_dos_CreateProc },
    { 930, thunk_dos_CliInitNewcli },
    { 936, thunk_dos_CliInitRun },
    { 150, thunk_dos_LoadSeg },
    { 156, thunk_dos_UnLoadSeg },
    { 768, thunk_dos_NewLoadSeg },
    { 774, thunk_dos_AddSegment_m },
    { 240, thunk_dos_DoPkt },
    { 642, thunk_dos_GetDeviceProc_m },
    { 648, thunk_dos_FreeDeviceProc_m },
    { 246, thunk_dos_SendPkt },
    { 252, thunk_dos_WaitPkt },
    { 258, thunk_dos_ReplyPkt },
    { 480, thunk_dos_ErrorReport_m },
    { 510, thunk_dos_GetConsoleTask_m },
    { 516, thunk_dos_SetConsoleTask_m },
    { 522, thunk_dos_GetFileSysTask_m },
    { 528, thunk_dos_SetFileSysTask_m },
    { 348, thunk_dos_VFWritef },
    { 354, thunk_dos_VFPrintf },
    {  54, thunk_dos_Input },
    {  60, thunk_dos_Output },
    { 948, thunk_dos_PutStr },
    {  48, thunk_dos_Write },
    {  42, thunk_dos_Read },
    {  30, thunk_dos_Open },
    {  36, thunk_dos_Close },
    {  66, thunk_dos_Seek },
    { 132, thunk_dos_IoErr },
    { 462, thunk_dos_SetIoErr },
    {  84, thunk_dos_Lock },
    {  90, thunk_dos_UnLock },
    { 102, thunk_dos_Examine },
    {  72, thunk_dos_DeleteFile },
    {  78, thunk_dos_Rename },
    { 954, thunk_dos_VPrintf },
    { 342, thunk_dos_FPuts },
    { 198, thunk_dos_Delay },
    { 126, thunk_dos_CurrentDir },
    { 576, thunk_dos_GetProgramName },
    { 594, thunk_dos_SetProgramDir },
    { 600, thunk_dos_GetProgramDir },
    { 798, thunk_dos_ReadArgs },
    { 858, thunk_dos_FreeArgs },
    { 0, NULL }
};
const ULONG m68kemu_thunks_dos_count = sizeof(m68kemu_thunks_dos) / sizeof(m68kemu_thunks_dos[0]);



/* intuition -198: OpenScreen(A0=newScreen) -> D0=screen */
/* A program finds its own screen through the bases: IntuitionBase's
   ActiveScreen/FirstScreen and GfxBase's ActiView (whose ViewPort is the
   screen's). SysInfo takes &IntuitionBase->ActiveScreen->ViewPort without
   looking, so a NULL there is a wild pointer. */
#define M68K_IB_ACTIVESCREEN 56
#define M68K_IB_FIRSTSCREEN  60
#define M68K_GB_ACTIVIEW     34
#define M68K_SIZEOF_VIEW     18
/* Programs also walk the system's screen list from FirstScreen (Blitz looks
   for the Workbench screen there): link shadows of the native screens */
void m68k_publish_screens(struct M68KEmuContext *ctx, ULONG ib, struct Library *native)
{
    struct IntuitionBase *ibase = (struct IntuitionBase *)native;
    ULONG link = ib + M68K_IB_FIRSTSCREEN, ms;
    ULONG ilock = LockIBase(0);

    for (struct Screen *scr = ibase->FirstScreen; scr; scr = scr->NextScreen)
    {
        if (!(ms = shadow_create_by_name(ctx, "Screen", scr))) break;
        m68k_write32(ctx, link, ms);
        link = ms;      /* NextScreen is the first field */
    }
    if (ibase->ActiveScreen && (ms = shadow_create_by_name(ctx, "Screen", ibase->ActiveScreen)))
        m68k_write32(ctx, ib + M68K_IB_ACTIVESCREEN, ms);
    UnlockIBase(ilock);
}

/* Publish GfxBase->DefaultFont as a 68k TextFont shadow and hold an
   OpenFont() reference to it for the life of the context. */
void m68k_publish_gfxbase(struct M68KEmuContext *ctx, ULONG gb, struct Library *native)
{
    struct GfxBase *gbase = (struct GfxBase *)native;
    struct TextFont *df = NULL;
    ULONG mf;

    if (!gbase)
        return;

    if (ctx->default_font)
    {
        mf = shadow_create_by_name(ctx, "TextFont", ctx->default_font);
        if (mf)
            m68k_write32(ctx, gb + M68K_GB_DEFAULTFONT, mf);
        return;
    }

    Forbid();
    if (gbase->DefaultFont && gbase->DefaultFont->tf_Message.mn_Node.ln_Name)
    {
        struct TextFont *src = gbase->DefaultFont;
        struct TextAttr ta;

        ta.ta_Name  = (STRPTR)src->tf_Message.mn_Node.ln_Name;
        ta.ta_YSize = src->tf_YSize;
        ta.ta_Style = src->tf_Style;
        ta.ta_Flags = src->tf_Flags;
        df = OpenFont(&ta);
    }
    Permit();

    if (!df)
        return;

    mf = shadow_create_by_name(ctx, "TextFont", df);
    if (!mf)
    {
        CloseFont(df);
        return;
    }
    ctx->default_font = df;
    m68k_write32(ctx, gb + M68K_GB_DEFAULTFONT, mf);
}

void m68k_gfxbase_cleanup(struct M68KEmuContext *ctx)
{
    if (ctx->default_font)
    {
        CloseFont(ctx->default_font);
        ctx->default_font = NULL;
    }
}

static void note_screen_in_bases(struct M68KEmuContext *ctx, ULONG ms, BOOL opened)
{
    ULONG ib = M68KEmu_FindLibBase(ctx, "intuition.library");
    ULONG gb = M68KEmu_FindLibBase(ctx, "graphics.library");

    if (ib)
    {
        if (opened)
        {
            m68k_write32(ctx, ib + M68K_IB_ACTIVESCREEN, ms);
            m68k_write32(ctx, ib + M68K_IB_FIRSTSCREEN, ms);
        }
        else
        {
            if (m68k_read32(ctx, ib + M68K_IB_ACTIVESCREEN) == ms) m68k_write32(ctx, ib + M68K_IB_ACTIVESCREEN, 0);
            if (m68k_read32(ctx, ib + M68K_IB_FIRSTSCREEN) == ms)  m68k_write32(ctx, ib + M68K_IB_FIRSTSCREEN, 0);
        }
    }
    if (gb)
    {
        ULONG view = m68k_read32(ctx, gb + M68K_GB_ACTIVIEW);
        if (opened)
        {
            if (!view)
                view = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_VIEW, 0);
            if (view)
            {
                m68k_write32(ctx, view, ms + M68K_SCR_VIEWPORT);     /* v_ViewPort */
                m68k_write32(ctx, gb + M68K_GB_ACTIVIEW, view);
            }
        }
        else if (view && m68k_read32(ctx, view) == ms + M68K_SCR_VIEWPORT)
        {
            m68k_write32(ctx, view, 0);
        }
    }
}

struct screen_req
{
    WORD left, top, width, height, depth;
    UBYTE dpen, bpen;
    UWORD type;
    CONST_STRPTR title;
    ULONG bitmap;               /* the program's BitMap to open on, or 0 */
    ULONG font;                 /* the program's TextAttr, or 0 */
    ULONG displayid;            /* SA_DisplayID, when has_displayid */
    BOOL has_displayid;
};

static void newscreen_in(struct M68KEmuContext *ctx, ULONG ns, struct screen_req *r)
{
    ULONG m68k_title = m68k_read32(ctx, ns + M68K_NS_DEFAULTTITLE);

    r->left   = (WORD)m68k_read16(ctx, ns + M68K_NS_LEFTEDGE);
    r->top    = (WORD)m68k_read16(ctx, ns + M68K_NS_TOPEDGE);
    r->width  = (WORD)m68k_read16(ctx, ns + M68K_NS_WIDTH);
    r->height = (WORD)m68k_read16(ctx, ns + M68K_NS_HEIGHT);
    r->depth  = (WORD)m68k_read16(ctx, ns + M68K_NS_DEPTH);
    r->dpen   = ctx->mem[ns + M68K_NS_DETAILPEN];
    r->bpen   = ctx->mem[ns + M68K_NS_BLOCKPEN];
    r->type   = m68k_read16(ctx, ns + M68K_NS_TYPE);
    r->font   = m68k_in_mem(ctx, ns, M68K_SIZEOF_NEWSCREEN)
        ? m68k_read32(ctx, ns + M68K_NS_FONT) : 0;
    r->title  = m68k_title ? (CONST_STRPTR)m68k_to_host(ctx, m68k_title) : NULL;
    r->bitmap = 0;
    if ((r->type & CUSTOMBITMAP) && m68k_in_mem(ctx, ns, M68K_NS_CUSTOMBITMAP + 4))
        r->bitmap = m68k_read32(ctx, ns + M68K_NS_CUSTOMBITMAP);
}

static ULONG open_screen(struct M68KEmuContext *ctx, const struct screen_req *r, struct TagItem *more);

static IPTR thunk_intuition_OpenScreen(struct M68KEmuContext *ctx, void *cpu)
{
    /* no display ID: neither ns_ViewModes nor an ExtNewScreen's tags are read */
    struct screen_req r = { 0, 0, 0, 0, 0, 0, 0, 0, NULL, 0, 0, 0, FALSE };
    ULONG ns = THUNK_A(0);

    if (!ns) return 0;
    newscreen_in(ctx, ns, &r);
    return open_screen(ctx, &r, NULL);
}

/* intuition -612: OpenScreenTagList(A0=newScreen, A1=tags): the tags
   override the NewScreen; those carrying 68k data are converted */
static IPTR thunk_intuition_OpenScreenTagList(struct M68KEmuContext *ctx, void *cpu)
{
    /* no size until the program gives one: open_screen has the default */
    struct screen_req r = { 0, 0, 0, 0, 8, 0, 1, CUSTOMSCREEN, NULL, 0, 0, 0, FALSE };
    struct TagItem t[24];
    APTR owned[4] = { NULL, NULL, NULL, NULL };
    ULONG state = THUNK_A(1), ti, errp = 0, ms;
    ULONG err = 0;
    int n = 0, no = 0;

    if (THUNK_A(0))
        newscreen_in(ctx, THUNK_A(0), &r);
    while ((ti = m68k_next_tag(ctx, &state)) && n < 20)
    {
        ULONG tag = m68k_read32(ctx, ti), data = m68k_read32(ctx, ti + 4);

        switch (tag)
        {
        case SA_Left:      r.left = (WORD)data; break;
        case SA_Top:       r.top = (WORD)data; break;
        case SA_Width:     r.width = (WORD)data; break;
        case SA_Height:    r.height = (WORD)data; break;
        case SA_Depth:     r.depth = (WORD)data; break;
        case SA_DetailPen: r.dpen = (UBYTE)data; break;
        case SA_BlockPen:  r.bpen = (UBYTE)data; break;
        case SA_Type:      r.type = (UWORD)data; break;
        case SA_Title:     r.title = data ? (CONST_STRPTR)m68k_to_host(ctx, data) : NULL; break;
        case SA_Font:      r.font = data; break;
        case SA_DisplayID: r.displayid = data; r.has_displayid = TRUE; break;
        case SA_ErrorCode: errp = data; break;
        case SA_BackFill:
            /* a 68k hook is not supported yet: it becomes the default
               backfill, so that the last tag of a list still wins */
            t[n].ti_Tag = tag;
            t[n++].ti_Data = (IPTR)(data == 1 ? LAYERS_NOBACKFILL : LAYERS_BACKFILL);
            break;
        case SA_BitMap:    r.bitmap = data; break;
        case SA_PubName:
            if (m68k_in_mem(ctx, data, 1) && no < 4)
            {
                ULONG len = strnlen((char *)ctx->mem + data, ctx->mem_size - data);
                if (!(owned[no] = AllocVec(len + 1, MEMF_ANY)))
                    break;
                memcpy(owned[no], ctx->mem + data, len);
                ((char *)owned[no])[len] = 0;
                t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)owned[no++];
            }
            break;
        case SA_PubTask:
            t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)FindTask(NULL);
            break;
        case SA_Pens:
        {
            ULONG c = 0, i;
            UWORD *pens;
            while (m68k_in_mem(ctx, data, 2 * c + 2) && m68k_read16(ctx, data + 2 * c) != 0xFFFF && c < 64)
                c++;
            if (data && no < 4 && (pens = AllocVec(2 * (c + 1), MEMF_ANY)))
            {
                for (i = 0; i < c; i++)
                    pens[i] = m68k_read16(ctx, data + 2 * i);
                pens[c] = (UWORD)~0;
                owned[no++] = pens;
                t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)pens;
            }
            break;
        }
        case SA_Colors32:
        {
            /* runs of (count << 16 | first, R, G, B ...), ended by a zero count */
            ULONG len = 0, i;
            ULONG *tab;
            while (m68k_in_mem(ctx, data, 4 * len + 4) && (m68k_read32(ctx, data + 4 * len) >> 16) && len < 4096)
                len += 1 + 3 * (m68k_read32(ctx, data + 4 * len) >> 16);
            if (data && no < 4 && (tab = AllocVec(4 * (len + 1), MEMF_ANY)))
            {
                for (i = 0; i < len; i++)
                    tab[i] = m68k_read32(ctx, data + 4 * i);
                tab[len] = 0;
                owned[no++] = tab;
                t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)tab;
            }
            break;
        }
        case SA_Colors:
        {
            /* ColorSpecs: WORD index, UWORD red, green, blue; index -1 ends */
            ULONG c = 0, i;
            struct ColorSpec *cs;
            while (m68k_in_mem(ctx, data, 8 * c + 8) && (WORD)m68k_read16(ctx, data + 8 * c) != -1 && c < 256)
                c++;
            if (data && no < 4 && (cs = AllocVec(sizeof(*cs) * (c + 1), MEMF_ANY)))
            {
                for (i = 0; i < c; i++)
                {
                    cs[i].ColorIndex = (WORD)m68k_read16(ctx, data + 8 * i);
                    cs[i].Red   = m68k_read16(ctx, data + 8 * i + 2);
                    cs[i].Green = m68k_read16(ctx, data + 8 * i + 4);
                    cs[i].Blue  = m68k_read16(ctx, data + 8 * i + 6);
                }
                cs[c].ColorIndex = -1;
                owned[no++] = cs;
                t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)cs;
            }
            break;
        }
        case SA_PubSig:
        case SA_Overscan:
        case SA_ShowTitle:
        case SA_Behind:
        case SA_Quiet:
        case SA_AutoScroll:
        case SA_FullPalette:
        case SA_ColorMapEntries:
        case SA_Draggable:
        case SA_Exclusive:
        case SA_SharePens:
        case SA_Interleaved:
        case SA_LikeWorkbench:
        case SA_SysFont:
            t[n].ti_Tag = tag; t[n++].ti_Data = data;
            break;
        }
    }
    t[n].ti_Tag = SA_ErrorCode; t[n++].ti_Data = (IPTR)&err;
    t[n].ti_Tag = TAG_DONE;
    ms = open_screen(ctx, &r, t);
    if (m68k_in_mem(ctx, errp, 4))
        m68k_write32(ctx, errp, err);
    /* the public name stays with the screen; the converted tables were copied */
    for (int i = 0; i < no; i++)
    {
        BOOL keep = FALSE;
        for (int k = 0; k < n; k++)
            if (t[k].ti_Tag == SA_PubName && t[k].ti_Data == (IPTR)owned[i] && ms)
                keep = TRUE;
        if (!keep)
            FreeVec(owned[i]);
    }
    return ms;
}

/* The screen on the program's own BitMap is closed or replaced: forget its
   planes, which stay the program's, and the copy of them last shown */
static void screen_bitmap_drop(struct M68KEmuContext *ctx)
{
    if (ctx->cbm_copy)
        M68KEmu_HeapFree(ctx, ctx->cbm_copy,
                         ctx->cbm_depth * ctx->cbm_height * ((ctx->cbm_width + 15) / 16) * 2 + ctx->cbm_width);
    ctx->cbm_copy = 0;
    ctx->cbm_screen = NULL;
}

/* A BitMap of the program's own to open a screen on (SA_BitMap, or
   CUSTOMBITMAP with ns_CustomBitMap): classic planes in its memory, depth 1
   to 8, covering the requested size or the native screen size on a defaulted
   axis. sc_BitMap gets its header and plane pointers. The copy starts as
   colour 0, which the new screen shows, so the first flush pushes what the
   planes hold within the native screen. */
static BOOL screen_bitmap_in(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr,
                             ULONG mbm, WORD req_w, WORD req_h)
{
    if (req_w <= 0) req_w = scr->Width;
    if (req_h <= 0) req_h = scr->Height;
    if (req_w <= 0 || req_h <= 0 || req_w > 16384 || req_h > 16384)
        return FALSE;
    if (!m68k_in_mem(ctx, mbm, 40) || shadow_lookup(ctx, mbm))
        return FALSE;

    ULONG width = (ULONG)req_w, height = (ULONG)req_h;
    ULONG row_bytes = ((width + 15) / 16) * 2;
    ULONG stride = m68k_read16(ctx, mbm);
    ULONG depth = ctx->mem[mbm + 5];
    if (depth < 1 || depth > 8 || m68k_read16(ctx, mbm + 2) < height)
        return FALSE;

    ULONG planes[8] = { 0 };
    for (ULONG i = 0; i < depth; i++)
        planes[i] = m68k_read32(ctx, mbm + 8 + 4 * i);

    ULONG plane_row = stride;
    if ((ctx->mem[mbm + 4] & BMF_INTERLEAVED) && depth > 1)
    {
        /* The distance between planes gives one plane's row size. The
           header's stride advances to the next row of the same plane. */
        if (planes[1] <= planes[0])
            return FALSE;
        plane_row = planes[1] - planes[0];
        if (plane_row > stride || plane_row * depth != stride)
            return FALSE;
        for (ULONG i = 2; i < depth; i++)
            if (planes[i] < planes[0] || planes[i] - planes[0] != i * plane_row)
                return FALSE;
    }
    if (row_bytes > plane_row)
        return FALSE;
    ULONG plane_span = stride * (height - 1) + row_bytes;
    for (ULONG i = 0; i < depth; i++)
        if (!m68k_in_mem(ctx, planes[i], plane_span))
            return FALSE;

    ULONG size = depth * height * row_bytes + width;
    ULONG copy = M68KEmu_HeapAlloc(ctx, size, 0);
    if (!copy)
        return FALSE;
    memset(ctx->mem + copy, 0, size);
    screen_bitmap_drop(ctx);            /* an earlier such screen stops following its planes */
    memcpy(ctx->mem + ms + M68K_SCR_BITMAP, ctx->mem + mbm, 40);
    memcpy(ctx->cbm_planes, planes, sizeof(planes));
    ctx->cbm_bpr = stride; ctx->cbm_depth = depth;
    ctx->cbm_width = width; ctx->cbm_height = height;
    ctx->cbm_copy = copy; ctx->cbm_screen = scr;
    m68k_screen_bitmap_flush(ctx);
    return TRUE;
}
static BOOL textattr_in(struct M68KEmuContext *ctx, ULONG m68k_ta, struct TextAttr *ta);

/* The nominal size of a mode in the display database that is available and
   can show depth; FALSE for an id the database does not have, such as a
   classic PAL or NTSC one on a graphics card. */
static BOOL screen_mode_size(ULONG id, ULONG depth, WORD *w, WORD *h)
{
    struct DisplayInfo disp;
    struct DimensionInfo dims;
    DisplayInfoHandle dh = (id != (ULONG)INVALID_ID) ? FindDisplayInfo(id) : NULL;

    if (!dh ||
        GetDisplayInfoData(dh, (UBYTE *)&disp, sizeof(disp), DTAG_DISP, id) < sizeof(disp) || disp.NotAvailable ||
        GetDisplayInfoData(dh, (UBYTE *)&dims, sizeof(dims), DTAG_DIMS, id) < sizeof(dims) || dims.MaxDepth < depth)
        return FALSE;
    LONG lw = (LONG)dims.Nominal.MaxX - (LONG)dims.Nominal.MinX + 1;
    LONG lh = (LONG)dims.Nominal.MaxY - (LONG)dims.Nominal.MinY + 1;

    if (lw <= 0 || lh <= 0 || lw > 32767 || lh > 32767)
        return FALSE;
    *w = (WORD)lw;
    *h = (WORD)lh;
    return TRUE;
}

/* Pick the explicit mode or accept one exact-size result on the source
   display. INVALID_ID keeps the default public screen's mode and size. */
static ULONG screen_mode_pick(const struct screen_req *r, ULONG wbmode, ULONG depth,
                              WORD wbw, WORD wbh, WORD *w, WORD *h)
{
    ULONG id;

    if (r->has_displayid && screen_mode_size(r->displayid, depth, w, h))
        return r->displayid;
    if (r->width <= 0 || r->height <= 0 || (r->width == wbw && r->height == wbh))
        return (ULONG)INVALID_ID;
    {
        struct TagItem bid[] =
        {
            { BIDTAG_SourceID,      (IPTR)wbmode },
            { BIDTAG_NominalWidth,  (IPTR)r->width },
            { BIDTAG_NominalHeight, (IPTR)r->height },
            { BIDTAG_DesiredWidth,  (IPTR)r->width },
            { BIDTAG_DesiredHeight, (IPTR)r->height },
            { BIDTAG_Depth,         (IPTR)depth },
            { TAG_DONE,             0 }
        };
        id = BestModeIDA(bid);
    }
    /* Accept the returned mode only at that size and on the source display. */
    if (id == (ULONG)INVALID_ID || (id & 0xFFFF0000) != (wbmode & 0xFFFF0000) ||
        !screen_mode_size(id, depth, w, h) || *w != r->width || *h != r->height)
        return (ULONG)INVALID_ID;
    return id;
}

static ULONG open_screen(struct M68KEmuContext *ctx, const struct screen_req *r, struct TagItem *more)
{
    WORD left = r->left, top = r->top, width = r->width, height = r->height, depth = r->depth;
    UBYTE dpen = r->dpen, bpen = r->bpen;
    UWORD type = r->type;
    CONST_STRPTR title = r->title;

    if (width <= 0) width = 640;
    if (height <= 0) height = 480;
    if (depth <= 0) depth = 8;

    /* Keep program plane sizes separate from the native screen request. */
    ULONG modeid = (ULONG)INVALID_ID;
    WORD  swidth = width < 640 ? 640 : width, sheight = height < 480 ? 480 : height, sdepth = depth < 8 ? 8 : depth;
    {
        struct Screen *wb = LockPubScreen(NULL);
        if (wb)
        {
            modeid  = GetVPModeID(&wb->ViewPort);
            swidth  = wb->Width;
            sheight = wb->Height;
            sdepth  = GetBitMapAttr(wb->RastPort.BitMap, BMA_DEPTH);
            UnlockPubScreen(NULL, wb);
        }
    }
    /* Request a different mode at its nominal size. Keep the public screen's
       depth, and keep its size when requesting its own mode. */
    if (modeid != (ULONG)INVALID_ID)
    {
        WORD mw = 0, mh = 0;
        ULONG pick = screen_mode_pick(r, modeid, (ULONG)sdepth, swidth, sheight, &mw, &mh);

        if (pick != (ULONG)INVALID_ID && pick != modeid)
        {
            modeid = pick; swidth = mw; sheight = mh;
        }
    }
    static struct TextAttr topaz8 = { (STRPTR)"topaz.font", 8, FS_NORMAL, FPF_ROMFONT | FPF_DESIGNED };
    /* The program's font when there is one to open, as Intuition opens it
       again for the screen; else topaz 8 */
    struct TextAttr pta;
    struct TextFont *pfont = NULL;
    if (r->font && textattr_in(ctx, r->font, &pta) && !(pfont = OpenFont(&pta)))
        pfont = OpenDiskFont(&pta);
    /* Intuition reopens the font by its registered name while we hold it. */
    if (pfont)
        pta.ta_Name = (STRPTR)pfont->tf_Message.mn_Node.ln_Name;
    struct Screen *scr = OpenScreenTags(NULL,
        SA_Left, (IPTR)left, SA_Top, (IPTR)top,
        SA_Width, (IPTR)swidth, SA_Height, (IPTR)sheight,
        SA_Depth, (IPTR)sdepth,
        SA_Font, (IPTR)(pfont ? &pta : &topaz8),
        SA_DetailPen, (IPTR)dpen, SA_BlockPen, (IPTR)bpen,
        SA_Title, (IPTR)title,
        SA_Type, (IPTR)(type & 0x000F),
        SA_ShowTitle, TRUE,
        (modeid != (ULONG)INVALID_ID) ? SA_DisplayID : TAG_IGNORE, (IPTR)modeid,
        more ? TAG_MORE : TAG_DONE, (IPTR)more);
    BOOL own_font = pfont != NULL;
    if (pfont)
        CloseFont(pfont);

    if (ctx->trace_calls)
        bug("[m68kemu] OpenScreen %dx%dx%d requested -> mode %08lx, screen %p %dx%d, %s font\n",
            (int)width, (int)height, (int)depth, (unsigned long)modeid, scr,
            scr ? (int)scr->Width : 0, scr ? (int)scr->Height : 0, own_font ? "its own" : "topaz 8");
    if (!scr) return 0;

    /* Paint the whole screen once: the display driver pushes damaged regions
       only, and a new screen's untouched area would keep whatever the
       framebuffer held (the boot console). With LAYERS_NOBACKFILL too:
       native leaves the screen alone there to keep a bitmap passed with
       SA_BitMap, but the program's SA_BitMap is not passed on: the native
       screen always gets a fresh bitmap, and a program's own BitMap is
       shown through m68k_screen_bitmap_flush() below. */
    SetRast(&scr->RastPort, 0);

    /* Allocate full m68k Screen (346 bytes) */
    ULONG ms = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_SCREEN, 0);
    if (!ms) { CloseScreen(scr); return 0; }
    shadow_register(ctx, ms, scr, M68K_SHADOW_SCREEN);

    /* Sync scalar fields at correct m68k offsets */
    m68k_write16(ctx, ms + M68K_SCR_LEFTEDGE, (UWORD)scr->LeftEdge);
    m68k_write16(ctx, ms + M68K_SCR_TOPEDGE,  (UWORD)scr->TopEdge);
    m68k_write16(ctx, ms + M68K_SCR_WIDTH,    (UWORD)scr->Width);
    m68k_write16(ctx, ms + M68K_SCR_HEIGHT,   (UWORD)scr->Height);
    m68k_write16(ctx, ms + M68K_SCR_FLAGS,    scr->Flags);
    if (scr->Title)
        m68k_write32(ctx, ms + M68K_SCR_TITLE, host_to_m68k(ctx, (void *)scr->Title));

    /* Embedded ViewPort — register as shadow */
    shadow_register(ctx, ms + M68K_SCR_VIEWPORT, &scr->ViewPort, 6);

    /* Embedded RastPort — register as shadow */
    /* Its 68k bytes start from the native RastPort, as a window's do: a
       program copies them into a RastPort of its own, whose twin takes
       every field from the copy. */
    memset(ctx->mem + ms + M68K_SCR_RASTPORT, 0, M68K_SIZEOF_RASTPORT);
    shadow_register(ctx, ms + M68K_SCR_RASTPORT, &scr->RastPort, 3);
    rp_state_out(ctx, ms + M68K_SCR_RASTPORT, &scr->RastPort, TRUE);
    m68k_screen_extras(ctx, ms, scr);

    /* sc_BitMap (offset 184): the program's own BitMap when it gave one,
       shown by m68k_screen_bitmap_flush() whenever the program waits, as
       native graphics code draws into its planes without the CPU; else real
       planes of the size the program asked for, so code that draws into the
       bitplanes has somewhere to draw; m68k_planar_touch() mirrors each
       written word onto the screen. */
    if (r->bitmap && screen_bitmap_in(ctx, ms, scr, r->bitmap, r->width, r->height))
    {
        m68k_write16(ctx, ms + M68K_SCR_FLAGS, scr->Flags | CUSTOMBITMAP);
        m68k_write32(ctx, ms + M68K_SCR_RASTPORT + 4, ms + M68K_SCR_BITMAP);  /* rp_BitMap */
        if (ctx->trace_calls)
            bug("[m68kemu] OpenScreen %08lx on the program's BitMap %08lx: depth %lu, %lu bytes per row, %lu rows\n",
                (unsigned long)ms, (unsigned long)r->bitmap, (unsigned long)ctx->cbm_depth,
                (unsigned long)ctx->cbm_bpr, (unsigned long)m68k_read16(ctx, r->bitmap + 2));
    }
    else
    {
        if (r->bitmap && ctx->trace_calls)
            bug("[m68kemu] OpenScreen %08lx on fresh planes: the program's BitMap %08lx does not qualify\n",
                (unsigned long)ms, (unsigned long)r->bitmap);
        ULONG bpr = (ULONG)((width + 15) / 16) * 2, rows = (ULONG)height, d = (ULONG)(depth > 8 ? 8 : depth > 0 ? depth : 1);
        ULONG psize = bpr * rows, i;
        ULONG base = (d <= 8 && psize) ? M68KEmu_HeapAlloc(ctx, psize * d, 0) : 0;
        m68k_write16(ctx, ms + 184 + 0, (UWORD)bpr);
        m68k_write16(ctx, ms + 184 + 2, (UWORD)rows);
        ctx->mem[ms + 184 + 4] = 0;
        ctx->mem[ms + 184 + 5] = (UBYTE)d;
        for (i = 0; i < 8; i++)
            m68k_write32(ctx, ms + 184 + 8 + i * 4, (base && i < d) ? base + i * psize : 0);
        m68k_write32(ctx, ms + M68K_SCR_RASTPORT + 4, ms + 184);          /* rp_BitMap */
        if (base)
        {
            memset(ctx->mem + base, 0, psize * d);
            ctx->plane_base = base; ctx->plane_size = psize; ctx->plane_bpr = bpr;
            ctx->plane_rows = rows; ctx->plane_depth = d; ctx->plane_screen = scr;
        }
    }

    note_screen_in_bases(ctx, ms, TRUE);

    return ms;
}

/* Forget the pens counted on a ColorMap that is going away: a ColorMap
   allocated later at the same address belongs to someone else, and
   m68k_pens_cleanup() must not release pens on it. */
static void pens_forget(struct M68KEmuContext *ctx, const struct ColorMap *cm)
{
    ULONG i = 0;
    if (!cm)
        return;
    while (i < ctx->num_pens)
    {
        if (ctx->pens[i].cm == cm)
            ctx->pens[i] = ctx->pens[--ctx->num_pens];
        else
            i++;
    }
}

/* intuition -66: CloseScreen(A0=screen) -> BOOL (V36+; 1.x ignores D0) */
static IPTR thunk_intuition_CloseScreen(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG ms = THUNK_A(0);
    struct Screen *scr = (struct Screen *)shadow_lookup(ctx, ms);
    if (scr)
    {
        struct ColorMap *cm = scr->ViewPort.ColorMap;
        BOOL ok = CloseScreen(scr);
        if (ctx->trace_calls)
            bug("[m68kemu] CloseScreen %08lx -> %d\n", (unsigned long)ms, (int)ok);
        /* a refused close (windows or visitors left) keeps the ColorMap */
        if (!ok)
            return FALSE;
        pens_forget(ctx, cm);
        if (ctx->cbm_screen == scr)
            screen_bitmap_drop(ctx);
        if (ctx->plane_screen == scr)
        {
            if (ctx->plane_base)
                M68KEmu_HeapFree(ctx, ctx->plane_base, ctx->plane_size * ctx->plane_depth);
            ctx->plane_base = 0; ctx->plane_screen = NULL;
        }
        note_screen_in_bases(ctx, ms, FALSE);
        shadow_destroy(ctx, shadow_find_layout("Screen"), ms);
        return (IPTR)ok;
    }
    return FALSE;
}

/* intuition -78: CloseWorkBench() */
static IPTR thunk_intuition_CloseWorkBench_m(struct M68KEmuContext *ctx, void *cpu)
{
    /* a copy of the Workbench screen, so that one that is not open is not
       opened (as LockPubScreen() would) just to be closed */
    struct Screen wb;
    struct ColorMap *cm = GetScreenData(&wb, sizeof(wb), WBENCHSCREEN, NULL) ? wb.ViewPort.ColorMap : NULL;
    LONG closed = CloseWorkBench();
    if (closed && cm)
        pens_forget(ctx, cm);
    return (IPTR)closed;
}

/* ── IntuiText m68k→native translation ── */
static void translate_intuitext(struct M68KEmuContext *ctx, ULONG m68k_it,
                                struct IntuiText *native, int max_chain)
{
    native->FrontPen  = ctx->mem[m68k_it + M68K_IT_FRONTPEN];
    native->BackPen   = ctx->mem[m68k_it + M68K_IT_BACKPEN];
    native->DrawMode  = ctx->mem[m68k_it + M68K_IT_DRAWMODE];
    native->LeftEdge  = (WORD)m68k_read16(ctx, m68k_it + M68K_IT_LEFTEDGE);
    native->TopEdge   = (WORD)m68k_read16(ctx, m68k_it + M68K_IT_TOPEDGE);
    native->ITextFont = NULL;
    ULONG m68k_ta = m68k_read32(ctx, m68k_it + M68K_IT_ITEXTFONT);
    if (m68k_ta && m68k_in_mem(ctx, m68k_ta, M68K_SIZEOF_TEXTATTR) && m68k_read32(ctx, m68k_ta + M68K_TA_NAME))
    {
        struct TextAttr *ta = (struct TextAttr *)AllocMem(sizeof(struct TextAttr), MEMF_CLEAR);
        if (ta)
        {
            ta->ta_Name  = (STRPTR)m68k_to_host(ctx, m68k_read32(ctx, m68k_ta + M68K_TA_NAME));
            ta->ta_YSize = m68k_read16(ctx, m68k_ta + M68K_TA_YSIZE);
            ta->ta_Style = ctx->mem[m68k_ta + M68K_TA_STYLE];
            ta->ta_Flags = ctx->mem[m68k_ta + M68K_TA_FLAGS];
            native->ITextFont = ta;
        }
    }
    ULONG m68k_text = m68k_read32(ctx, m68k_it + M68K_IT_ITEXT);
    native->IText     = m68k_text ? (STRPTR)m68k_to_host(ctx, m68k_text) : NULL;
    ULONG m68k_next = m68k_read32(ctx, m68k_it + M68K_IT_NEXTTEXT);
    if (m68k_next && max_chain > 1) {
        struct IntuiText *next = (struct IntuiText *)AllocMem(sizeof(struct IntuiText), MEMF_CLEAR);
        if (next) { translate_intuitext(ctx, m68k_next, next, max_chain - 1); native->NextText = next; }
    } else
        native->NextText = NULL;
}

static void free_intuitext_chain(struct IntuiText *it)
{
    struct IntuiText *n;
    if (it->ITextFont) FreeMem(it->ITextFont, sizeof(struct TextAttr));
    for (n = it->NextText; n; )
    {
        struct IntuiText *tmp = n->NextText;
        if (n->ITextFont) FreeMem(n->ITextFont, sizeof(struct TextAttr));
        FreeMem(n, sizeof(struct IntuiText));
        n = tmp;
    }
}

/* intuition -348: AutoRequest(A0=win, A1=body, A2=posText, A3=negText, D0-D3) */
static IPTR thunk_intuition_AutoRequest(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *win = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    ULONG m_body = THUNK_A(1), m_pos = THUNK_A(2), m_neg = THUNK_A(3);
    struct IntuiText body, pos, neg;
    memset(&body, 0, sizeof(body)); memset(&pos, 0, sizeof(pos)); memset(&neg, 0, sizeof(neg));
    if (m_body) translate_intuitext(ctx, m_body, &body, 8);
    if (m_pos) translate_intuitext(ctx, m_pos, &pos, 1);
    if (m_neg) translate_intuitext(ctx, m_neg, &neg, 1);
    BOOL result = AutoRequest(win, m_body ? &body : NULL, m_pos ? &pos : NULL, m_neg ? &neg : NULL,
                              THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3));
    if (m_body) free_intuitext_chain(&body);
    if (m_pos) free_intuitext_chain(&pos);
    if (m_neg) free_intuitext_chain(&neg);
    return (IPTR)result;
}

/* intuition -690: GetScreenDrawInfo(A0=screen): the DrawInfo in 68k layout,
   one per native DrawInfo */
static IPTR thunk_intuition_GetScreenDrawInfo_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Screen *scr = THUNK_A(0) ? (struct Screen *)shadow_lookup(ctx, THUNK_A(0)) : NULL;
    const struct M68KStructLayout *l = shadow_find_layout("DrawInfo");
    struct DrawInfo *dri;

    if (!scr || !l || !(dri = GetScreenDrawInfo(scr)))
        return 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].native_ptr == dri && ctx->shadow_map[i].type == l->shadow_type)
        {
            FreeScreenDrawInfo(scr, dri);   /* the one reference the program holds is the first */
            return ctx->shadow_map[i].m68k_addr;
        }
    return shadow_create(ctx, l, dri);
}

/* intuition -696: FreeScreenDrawInfo(A0=screen, A1=drawInfo): the 68k copy
   stays for the next GetScreenDrawInfo */
static IPTR thunk_intuition_FreeScreenDrawInfo_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx; (void)cpu;
    return 0;
}

/* intuition -426: GetScreenData(A0=buffer, D0=size, D1=type, A1=screen)
   The program's buffer is an m68k Screen: copy the screen's shadow into it. */
static IPTR thunk_intuition_GetScreenData_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG buf = THUNK_A(0), size = THUNK_D(0), type = THUNK_D(1), ms;
    struct Screen *scr, *locked = NULL;

    if (!buf || buf >= ctx->mem_size || !size)
        return FALSE;
    if (type == WBENCHSCREEN)
        scr = locked = LockPubScreen((CONST_STRPTR)"Workbench");
    else
        scr = THUNK_A(1) ? (struct Screen *)shadow_lookup(ctx, THUNK_A(1)) : NULL;
    if (!scr)
        return FALSE;
    ms = shadow_create_by_name(ctx, "Screen", scr);
    if (ms)
    {
        if (size > M68K_SIZEOF_SCREEN) size = M68K_SIZEOF_SCREEN;
        if (!m68k_in_mem(ctx, buf, size)) size = buf && buf < ctx->mem_size ? ctx->mem_size - buf : 0;
        memmove(ctx->mem + buf, ctx->mem + ms, size);
    }
    if (locked)
        UnlockPubScreen(NULL, locked);
    return ms ? TRUE : FALSE;
}

/* The arguments of TextFormat and then GadgetFormat are one m68k datastream. */
static BOOL prepare_easy_request(struct M68KEmuContext *ctx, ULONG mes, ULONG margs,
                                struct EasyStruct *es, STRPTR *format, APTR *stream, ULONG *size)
{
    if (!mes)
        return FALSE;
    memset(es, 0, sizeof(*es));
    es->es_StructSize   = sizeof(*es);
    es->es_Flags        = m68k_read32(ctx, mes + 4);
    es->es_Title        = (CONST_STRPTR)m68k_to_host(ctx, m68k_read32(ctx, mes + 8));
    es->es_TextFormat   = (CONST_STRPTR)m68k_to_host(ctx, m68k_read32(ctx, mes + 12));
    es->es_GadgetFormat = (CONST_STRPTR)m68k_to_host(ctx, m68k_read32(ctx, mes + 16));
    if (!es->es_TextFormat || !es->es_GadgetFormat)
        return FALSE;

    if (margs)
    {
        ULONG lt = strlen(es->es_TextFormat), lg = strlen(es->es_GadgetFormat);
        STRPTR both = AllocVec(lt + lg + 1, MEMF_ANY);
        if (both)
        {
            CopyMem(es->es_TextFormat, both, lt);
            CopyMem(es->es_GadgetFormat, both + lt, lg + 1);
            *stream = m68k_to_native_fmt_stream(ctx, both, margs, size);
            *format = both;
        }
    }
    return TRUE;
}

/* intuition -588: EasyRequestArgs(A0=window, A1=easyStruct, A2=IDCMP_ptr, A3=args) */
static IPTR thunk_intuition_EasyRequestArgs(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *win = THUNK_A(0) ? (struct Window *)shadow_lookup(ctx, THUNK_A(0)) : NULL;
    ULONG midcmp = THUNK_A(2), idcmp = 0, size = 0;
    struct EasyStruct es;
    STRPTR format = NULL;
    APTR stream = NULL;
    LONG r;

    if (!prepare_easy_request(ctx, THUNK_A(1), THUNK_A(3), &es, &format, &stream, &size))
        return 0;
    if (midcmp)
        idcmp = m68k_read32(ctx, midcmp);

    r = EasyRequestArgs(win, &es, midcmp ? &idcmp : NULL, (RAWARG)stream);

    if (midcmp)
        m68k_write32(ctx, midcmp, idcmp);
    if (stream)
        FreeMem(stream, size);
    FreeVec(format);
    return (IPTR)(ULONG)r;
}

/* intuition -594: BuildEasyRequestArgs(A0=window, A1=easyStruct, D0=IDCMP, A3=args)
   The program gets the requester as a Window of its own kind, so that it
   can wait on the UserPort itself; 0 and 1 are results, not windows. */
static IPTR thunk_intuition_BuildEasyRequestArgs(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *win = THUNK_A(0) ? (struct Window *)shadow_lookup(ctx, THUNK_A(0)) : NULL;
    struct Window *req;
    struct EasyStruct es;
    STRPTR format = NULL;
    APTR stream = NULL;
    ULONG size = 0, result;

    if (!prepare_easy_request(ctx, THUNK_A(1), THUNK_A(3), &es, &format, &stream, &size))
        return 0;
    req = BuildEasyRequestArgs(win, &es, THUNK_D(0), (RAWARG)stream);
    if (stream)
        FreeMem(stream, size);
    FreeVec(format);
    if ((IPTR)req <= 1)
        return (IPTR)req;
    /* with no room for the Window, the requester goes as it came: a plain
       CloseWindow() would leave intuition's requester data behind */
    if (!(result = setup_window_shadow(ctx, req)))
        FreeSysRequest(req);
    return result;
}

static struct Window *sysrequest_window(struct M68KEmuContext *ctx, ULONG mw)
{
    return mw <= 1 ? (struct Window *)(IPTR)mw : (struct Window *)shadow_lookup(ctx, mw);
}

/* Intuition borrows the body chain and gadget label strings until close. */
struct M68KSysRequestText
{
    struct M68KSysRequestText *next;
    ULONG window;
    struct IntuiText text[3];
};

static void free_sysrequest_text(struct M68KSysRequestText *texts)
{
    for (unsigned i = 0; i < 3; i++)
        free_intuitext_chain(&texts->text[i]);
    FreeMem(texts, sizeof(*texts));
}

/* intuition -360: BuildSysRequest(A0=window, A1=body, A2=positive, A3=negative,
                                    D0=IDCMP, D1=width, D2=height) */
static IPTR thunk_intuition_BuildSysRequest(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *win = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    struct M68KSysRequestText *texts = AllocMem(sizeof(*texts), MEMF_CLEAR);
    const ULONG guest_text[3] = { THUNK_A(1), THUNK_A(2), THUNK_A(3) };
    struct IntuiText *native_text[3] = { NULL, NULL, NULL };
    struct Window *req;
    IPTR result;

    if (!texts)
        return 0;
    for (unsigned i = 0; i < 3; i++)
    {
        if (guest_text[i])
        {
            native_text[i] = &texts->text[i];
            translate_intuitext(ctx, guest_text[i], native_text[i], i == 0 ? 8 : 1);
        }
    }
    req = BuildSysRequest(win, native_text[0], native_text[1], native_text[2],
                          THUNK_D(0), (WORD)THUNK_D(1), (WORD)THUNK_D(2));
    if ((IPTR)req <= 1)
    {
        free_sysrequest_text(texts);
        return (IPTR)req;
    }
    /* as in BuildEasyRequestArgs(), a requester the program cannot be
       given is freed as a requester, and only then its texts */
    if (!(result = setup_window_shadow(ctx, req)))
    {
        FreeSysRequest(req);
        free_sysrequest_text(texts);
        return 0;
    }

    texts->window = (ULONG)result;
    texts->next = ctx->sysrequest_texts;
    ctx->sysrequest_texts = texts;
    return result;
}

/* intuition -600: SysReqHandler(A0=window, A1=IDCMP_ptr, D0=wait) */
static IPTR thunk_intuition_SysReqHandler_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG midcmp = THUNK_A(1), idcmp = 0;
    BOOL has = midcmp && m68k_in_mem(ctx, midcmp, 4);
    LONG result;

    if (has)
        idcmp = m68k_read32(ctx, midcmp);
    result = SysReqHandler(sysrequest_window(ctx, THUNK_A(0)), has ? &idcmp : NULL, THUNK_D(0));
    if (has)
        m68k_write32(ctx, midcmp, idcmp);
    return (IPTR)result;
}

/* intuition -372: FreeSysRequest(A0=window) */
static IPTR thunk_intuition_FreeSysRequest_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mw = THUNK_A(0);
    struct Window *req = sysrequest_window(ctx, mw);
    struct M68KSysRequestText *texts = NULL;

    if ((IPTR)req > 1)
    {
        if (!m68k_console_close_window(ctx, req) || sysrequest_window(ctx, mw) != req)
            return 0;
        if (!idcmp_release_window(ctx, mw, req, req->UserPort, TRUE))
        {
            m68k_log(ctx, "FreeSysRequest refused: device reply port still in use");
            return 0;
        }
        struct M68KSysRequestText **entry = &ctx->sysrequest_texts;
        while (*entry && (*entry)->window != mw)
            entry = &(*entry)->next;
        if ((texts = *entry))
            *entry = texts->next;
    }
    FreeSysRequest(req);
    if (texts)
        free_sysrequest_text(texts);
    if ((IPTR)req > 1)
        shadow_destroy(ctx, shadow_find_layout("Window"), mw);
    return 0;
}

/* At teardown, while the Window shadows still resolve and before the
   program's memory goes: a system requester the program did not free is
   freed as a requester, then its texts. */
void m68k_sysrequest_cleanup(struct M68KEmuContext *ctx)
{
    struct M68KSysRequestText **entry = &ctx->sysrequest_texts;
    while (*entry)
    {
        struct M68KSysRequestText *texts = *entry;
        struct Window *req = (struct Window *)shadow_lookup(ctx, texts->window);

        /* Device cleanup can leave a stalled unit live, or a request that
           still replies to this window's port. Keep the Window and the
           texts Intuition borrows, without starting another wait. */
        if (req && m68k_devices_need_window(ctx, req))
        {
            entry = &texts->next;
            continue;
        }
        *entry = texts->next;
        if (req)
            FreeSysRequest(req);
        free_sysrequest_text(texts);
    }
}

/* ── Graphics shadow-aware thunks ──────────────────────────────── */

/* an m68k struct BitMap: BytesPerRow(2) Rows(2) Flags(1) Depth(1) pad(2) Planes[8](4 each) */
struct M68KBitMapView { ULONG bpr, rows, depth; ULONG planes[8]; };
static BOOL bitmap_view(struct M68KEmuContext *ctx, ULONG mbm, struct M68KBitMapView *v);
static void bitmap_native(struct M68KEmuContext *ctx, struct M68KBitMapView *v, struct BitMap *nb);

/* A BitMap the program names: a native one (shadow or handle), a screen's
   m68k view (its sc_BitMap), or planes in the program's memory, which get
   a native planar BitMap in scratch */
struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG mb, struct BitMap *scratch)
{
    struct BitMap *bm;
    struct M68KBitMapView v;

    if (!mb)
        return NULL;
    if ((bm = (struct BitMap *)shadow_lookup(ctx, mb)))
        return bm;
    if (mb >= M68KEMU_HANDLE_BASE)
        return (struct BitMap *)m68k_bptr_in(ctx, mb);
    const struct M68KStructLayout *layout = shadow_find_layout("Screen");
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr + M68K_SCR_BITMAP == mb &&
            (ctx->shadow_map[i].type == 5 || (layout && ctx->shadow_map[i].type == layout->shadow_type)))
            return ((struct Screen *)ctx->shadow_map[i].native_ptr)->RastPort.BitMap;
    if (!scratch || !bitmap_view(ctx, mb, &v))
        return NULL;
    bitmap_native(ctx, &v, scratch);
    return scratch;
}

/* A RastPort in the program's own memory (InitRastPort on its own BitMap)
   gets a native twin, made once; the program's fields are copied in before
   every call, and rp_state_out() copies pens and text state back after */
#define SHADOW_OWNRP 14
#define SHADOW_NATIVE_RP 3  /* Window, Screen or BOOPSI method RastPort */
struct M68KOwnRP { struct RastPort rp; struct BitMap bm; UBYTE seen[M68KEMU_RP_SEEN_SIZE]; };

/* Where the bridge keeps what it last saw or wrote in a 68k RastPort:
   in the twin of the program's own one, else for a window's or screen's
   in a small table (NULL for any other shadow). A missing entry starts
   from the bytes there now, so nothing is copied in that the program has
   not changed since. */
static UBYTE *rp_seen(struct M68KEmuContext *ctx, ULONG mrp, struct RastPort *rp)
{
    UWORD i;

    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mrp)
        {
            if (ctx->shadow_map[i].type == SHADOW_OWNRP)
                return ((struct M68KOwnRP *)ctx->shadow_map[i].native_ptr)->seen;
            if (ctx->shadow_map[i].type != SHADOW_NATIVE_RP)
                return NULL;
            break;
        }
    for (i = 0; i < M68KEMU_RP_SEEN_MAX; i++)
        if (ctx->rp_seen[i].mrp == mrp && ctx->rp_seen[i].rp == rp)
            return ctx->rp_seen[i].seen;
    i = ctx->rp_seen_next++ % M68KEMU_RP_SEEN_MAX;
    ctx->rp_seen[i].mrp = mrp;
    ctx->rp_seen[i].rp = rp;
    memcpy(ctx->rp_seen[i].seen, ctx->mem + mrp + 24, M68KEMU_RP_SEEN_SIZE);
    return ctx->rp_seen[i].seen;
}

/* The scalars a program writes straight into a RastPort: the gfxmacros.h
   SetOPen, BNDRYOFF and SetDrPt, the old SetWrMsk, and pens, DrawMode,
   pen size, AlgoStyle, TxSpacing and the pen position. Native calls
   change the RastPort too without the 68k copy following (InitRastPort,
   SetWriteMask, SetOutlinePen, the line pattern counter and FRST_DOT of
   Draw), so a field is copied in only when its 68k bytes differ from
   seen[], and of Flags only the public bits that differ; force copies
   them all into a new twin. */
#define M68K_RP_FLAGS_PUBLIC 0x003F

static void rp_fields_in(struct M68KEmuContext *ctx, ULONG mrp, struct RastPort *rp,
                         UBYTE *seen, BOOL force)
{
#define RP_CHANGED(o, n) (force || memcmp(g + (o), seen + (o) - 24, (n)))
    const UBYTE *g = ctx->mem + mrp;
    UWORD flags = m68k_read16(ctx, mrp + 32);
    UWORD bits = (flags ^ ((seen[8] << 8) | seen[9])) & M68K_RP_FLAGS_PUBLIC;
    BYTE cnt = rp->linpatcnt;

    if (RP_CHANGED(25, 2) || RP_CHANGED(28, 1))
    {
        /* the setter, as it also ends AROS's pen-less mode */
        SetABPenDrMd(rp, g[25], g[26], g[28]);
        rp->linpatcnt = cnt;
    }
    if (RP_CHANGED(24, 1))
        rp->Mask = g[24];
    if (RP_CHANGED(27, 1))
        rp->AOlPen = (BYTE)g[27];
    if (RP_CHANGED(30, 1))
        rp->linpatcnt = (BYTE)g[30];
    if (force)
        bits = M68K_RP_FLAGS_PUBLIC;
    rp->Flags = (rp->Flags & ~bits) | (flags & bits);
    if (RP_CHANGED(34, 2))
        rp->LinePtrn = m68k_read16(ctx, mrp + 34);
    if (RP_CHANGED(36, 2))
        rp->cp_x = (WORD)m68k_read16(ctx, mrp + 36);
    if (RP_CHANGED(38, 2))
        rp->cp_y = (WORD)m68k_read16(ctx, mrp + 38);
    if (RP_CHANGED(48, 2))
        rp->PenWidth = (WORD)m68k_read16(ctx, mrp + 48);
    if (RP_CHANGED(50, 2))
        rp->PenHeight = (WORD)m68k_read16(ctx, mrp + 50);
    if (RP_CHANGED(56, 1))
        rp->AlgoStyle = g[56];
    if (RP_CHANGED(64, 2))
        rp->TxSpacing = (WORD)m68k_read16(ctx, mrp + 64);
    memcpy(seen, g + 24, M68KEMU_RP_SEEN_SIZE);
#undef RP_CHANGED
}

static struct RastPort *own_rp_in(struct M68KEmuContext *ctx, ULONG mrp, struct M68KOwnRP *own,
                                  BOOL fresh)
{
    struct RastPort *rp = &own->rp;
    struct TextFont *tf = (struct TextFont *)shadow_lookup(ctx, m68k_read32(ctx, mrp + 52));
    ULONG ml = m68k_read32(ctx, mrp);

    rp->BitMap = m68k_bitmap_in(ctx, m68k_read32(ctx, mrp + 4), &own->bm);
    rp->Layer = ml ? (struct Layer *)shadow_lookup(ctx, ml) : NULL;
    if (tf && rp->Font != tf)
        SetFont(rp, tf);
    rp_fields_in(ctx, mrp, rp, own->seen, fresh);
    return rp;
}

struct RastPort *resolve_rp(struct M68KEmuContext *ctx, ULONG m68k_rp)
{
    struct M68KOwnRP *own;

    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m68k_rp)
        {
            struct RastPort *rp = (struct RastPort *)ctx->shadow_map[i].native_ptr;

            if (ctx->shadow_map[i].type == SHADOW_OWNRP)
                return own_rp_in(ctx, m68k_rp, (struct M68KOwnRP *)rp, FALSE);
            if (ctx->shadow_map[i].type == SHADOW_NATIVE_RP && m68k_in_mem(ctx, m68k_rp, M68K_SIZEOF_RASTPORT))
                rp_fields_in(ctx, m68k_rp, rp, rp_seen(ctx, m68k_rp, rp), FALSE);
            return rp;
        }
    if (!m68k_in_mem(ctx, m68k_rp, 100) || m68k_rp >= M68KEMU_HANDLE_BASE)
        return NULL;
    if (!(own = AllocVec(sizeof(*own), MEMF_CLEAR)))
        return NULL;
    InitRastPort(&own->rp);
    if (!shadow_register(ctx, m68k_rp, own, SHADOW_OWNRP))
    {
        FreeVec(own);
        return NULL;
    }
    ctx->num_own_rps++;
    return own_rp_in(ctx, m68k_rp, own, TRUE);
}

static void own_rp_free(struct M68KOwnRP *own)
{
    if (!own)
        return;
    /* SetRPAttrsA() may attach driver data in RP_Extra whose first field
       names the owning RastPort; free it only when it belongs to this twin. */
    if (own->rp.RP_Extra && *(struct RastPort **)own->rp.RP_Extra == &own->rp)
    {
        FreeVec(own->rp.RP_Extra);
        own->rp.RP_Extra = NULL;
    }
    FreeVec(own);
}

/* Guest heap memory [start, end) was freed: evict any SHADOW_OWNRP twins
   registered inside it so recycled addresses do not resolve to a stale
   M68KOwnRP, and free each twin (and any owned RP_Extra) once. */
void m68k_own_rps_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    if (!ctx->num_own_rps)
        return;
    for (UWORD i = 0; i < ctx->num_shadows; )
    {
        if (ctx->shadow_map[i].type == SHADOW_OWNRP &&
            ctx->shadow_map[i].m68k_addr >= start &&
            ctx->shadow_map[i].m68k_addr < end)
        {
            struct M68KOwnRP *own = (struct M68KOwnRP *)ctx->shadow_map[i].native_ptr;
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            ctx->num_own_rps--;
            own_rp_free(own);
            if (!ctx->num_own_rps)
                break;
        }
        else
            i++;
    }
}

/* Context teardown: free every remaining SHADOW_OWNRP twin in shadow_map[]. */
void m68k_own_rps_cleanup(struct M68KEmuContext *ctx)
{
    for (UWORD i = 0; i < ctx->num_shadows; )
    {
        if (ctx->shadow_map[i].type == SHADOW_OWNRP)
        {
            struct M68KOwnRP *own = (struct M68KOwnRP *)ctx->shadow_map[i].native_ptr;
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            own_rp_free(own);
        }
        else
            i++;
    }
    ctx->num_own_rps = 0;
}

/* After a call that changes a RastPort the program reads back (its own
   text renderer reads Font, pens, DrawMode and the text metrics; layout
   code reads TxHeight and the pen position), copy that state into the
   m68k RastPort shadow. A RastPort in the program's memory is its own. */
static void rp_state_out(struct M68KEmuContext *ctx, ULONG mrp, struct RastPort *rp, BOOL font)
{
    UBYTE *seen;

    if (!mrp || !rp || shadow_lookup(ctx, mrp) != rp)
        return;
    ctx->mem[mrp + 24] = rp->Mask;
    ctx->mem[mrp + 25] = rp->FgPen;
    ctx->mem[mrp + 26] = rp->BgPen;
    ctx->mem[mrp + 27] = rp->AOlPen;
    ctx->mem[mrp + 28] = rp->DrawMode;
    ctx->mem[mrp + 30] = rp->linpatcnt;
    m68k_write16(ctx, mrp + 32, (m68k_read16(ctx, mrp + 32) & ~M68K_RP_FLAGS_PUBLIC) |
                                (rp->Flags & M68K_RP_FLAGS_PUBLIC));
    m68k_write16(ctx, mrp + 34, rp->LinePtrn);
    m68k_write16(ctx, mrp + 36, rp->cp_x);
    m68k_write16(ctx, mrp + 38, rp->cp_y);
    m68k_write16(ctx, mrp + 48, rp->PenWidth);
    m68k_write16(ctx, mrp + 50, rp->PenHeight);
    if (font)
        m68k_write32(ctx, mrp + 52, rp->Font ? shadow_create_by_name(ctx, "TextFont", rp->Font) : 0);
    ctx->mem[mrp + 56] = rp->AlgoStyle;
    ctx->mem[mrp + 57] = rp->TxFlags;
    m68k_write16(ctx, mrp + 58, rp->TxHeight);
    m68k_write16(ctx, mrp + 60, rp->TxWidth);
    m68k_write16(ctx, mrp + 62, rp->TxBaseline);
    m68k_write16(ctx, mrp + 64, rp->TxSpacing);
    if ((seen = rp_seen(ctx, mrp, rp)))
        memcpy(seen, ctx->mem + mrp + 24, M68KEMU_RP_SEEN_SIZE);
}

/* A BOOPSI method may borrow a window port or receive a short-lived clone.
   Only the call that registered the port removes it, even across nested draws. */
ULONG m68k_method_rp(struct M68KEmuContext *ctx, struct RastPort *rp, ULONG *owned)
{
    ULONG mrp, layer = 0, bitmap = 0;

    *owned = 0;
    if (!rp)
        return 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        APTR p = ctx->shadow_map[i].native_ptr;
        UWORD type = ctx->shadow_map[i].type;

        if (!p || ctx->shadow_map[i].saved_addr_only)
            continue;
        if (p == rp && (type == SHADOW_NATIVE_RP || type == SHADOW_OWNRP))
            return ctx->shadow_map[i].m68k_addr;
        if (p == rp->Layer && type == M68K_SHADOW_LAYER)
            layer = ctx->shadow_map[i].m68k_addr;
        if (p == rp->BitMap)
            bitmap = ctx->shadow_map[i].m68k_addr;
    }
    mrp = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_RASTPORT, MEMF_CLEAR);
    if (!mrp)
        return 0;
    if (!shadow_register(ctx, mrp, rp, SHADOW_NATIVE_RP))
    {
        M68KEmu_HeapFree(ctx, mrp, M68K_SIZEOF_RASTPORT);
        return 0;
    }
    *owned = mrp;
    m68k_write32(ctx, mrp + M68K_RP_LAYER, layer);
    m68k_write32(ctx, mrp + 4, bitmap);
    rp_state_out(ctx, mrp, rp, TRUE);
    return mrp;
}

/* graphics -240: Move(A1=rp, D0=x, D1=y) */
static IPTR thunk_gfx_Move(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    Move(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -60: Text(A1=rp, A0=string, D0=count) */
static IPTR thunk_gfx_Text(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    CONST_STRPTR str = (CONST_STRPTR)THUNK_PTR(0);
    Text(rp, str, (ULONG)THUNK_D(0));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -342: SetAPen(A1=rp, D0=pen) */
static IPTR thunk_gfx_SetAPen(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    SetAPen(rp, (ULONG)THUNK_D(0));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -348: SetBPen(A1=rp, D0=pen) */
static IPTR thunk_gfx_SetBPen(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    SetBPen(rp, (ULONG)THUNK_D(0));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -354: SetDrMd(A1=rp, D0=mode) */
static IPTR thunk_gfx_SetDrMd(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    SetDrMd(rp, (ULONG)THUNK_D(0));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* Programs set area fill patterns in place via SetAfPt() (AreaPtrn at +8,
   AreaPtSz at +29), without calling graphics.library. AROS BltPattern()
   and the HIDD PutPattern methods read pattern words big-endian
   (AROS_BE2WORD), matching 68k memory, so map a valid guest pattern for
   the call and restore the native RastPort fields afterwards so no
   pointer into guest memory remains on a window or screen RastPort. */
struct M68KRPAreaPtrn
{
    const UWORD *ptrn;
    BYTE ptsz;
    BOOL saved;
};

static void rp_areaptrn_in(struct M68KEmuContext *ctx, ULONG mrp,
                           struct RastPort *rp, struct M68KRPAreaPtrn *save)
{
    ULONG mp, planes, nbytes;
    int ptsz, shift;

    save->saved = FALSE;
    if (!rp || !m68k_in_mem(ctx, mrp, M68K_SIZEOF_RASTPORT) || mrp >= M68KEMU_HANDLE_BASE)
        return;

    save->ptrn = rp->AreaPtrn;
    save->ptsz = rp->AreaPtSz;
    save->saved = TRUE;
    rp->AreaPtrn = NULL;
    rp->AreaPtSz = 0;

    mp = m68k_read32(ctx, mrp + M68K_RP_AREAPTRN);
    if (!mp || (mp & 1) || mp >= M68KEMU_HANDLE_BASE)
        return;

    ptsz = (int)(BYTE)ctx->mem[mrp + M68K_RP_AREAPTSZ];
    shift = ptsz < 0 ? -ptsz : ptsz;
    if (shift > 14)
        return;

    planes = 1;
    if (ptsz < 0)
    {
        if (!rp->BitMap || !rp->BitMap->Depth)
            return;
        planes = rp->BitMap->Depth;
    }

    nbytes = (1UL << shift) * 2UL * planes;
    if (!m68k_in_mem(ctx, mp, nbytes))
        return;

    rp->AreaPtrn = (const UWORD *)(ctx->mem + mp);
    rp->AreaPtSz = (BYTE)ptsz;
}

static void rp_areaptrn_out(struct RastPort *rp, const struct M68KRPAreaPtrn *save)
{
    if (rp && save->saved)
    {
        rp->AreaPtrn = save->ptrn;
        rp->AreaPtSz = save->ptsz;
    }
}

/* graphics -306: RectFill(A1=rp, D0=xMin, D1=yMin, D2=xMax, D3=yMax) */
static IPTR thunk_gfx_RectFill(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    struct M68KRPAreaPtrn pat;

    if (!rp)
        return 0;
    rp_areaptrn_in(ctx, THUNK_A(1), rp, &pat);
    RectFill(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1), (WORD)THUNK_D(2), (WORD)THUNK_D(3));
    rp_areaptrn_out(rp, &pat);
    return 0;
}

/* graphics -312: BltPattern(A1=rp, A0=mask, D0=xMin, D1=yMin, D2=xMax, D3=yMax, D4=byteCnt) */
static IPTR thunk_gfx_BltPattern_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    ULONG mmask = THUNK_A(0);
    WORD xMin = (WORD)THUNK_D(0), yMin = (WORD)THUNK_D(1);
    WORD xMax = (WORD)THUNK_D(2), yMax = (WORD)THUNK_D(3);
    WORD byteCnt = (WORD)THUNK_D(4);
    PLANEPTR mask = NULL;
    struct M68KRPAreaPtrn pat;

    if (!rp || xMax < xMin || yMax < yMin)
        return 0;
    if (mmask)
    {
        LONG w = (LONG)xMax - (LONG)xMin + 1;
        LONG h = (LONG)yMax - (LONG)yMin + 1;
        ULONG row_bytes = ((ULONG)(w + 15) >> 4) * 2UL;
        ULONG mask_bytes;

        if (byteCnt < 0 || (h > 1 && (byteCnt & 1)) || (mmask & 1) || mmask >= M68KEMU_HANDLE_BASE)
            return 0;
        mask_bytes = (ULONG)(h - 1) * (ULONG)byteCnt + row_bytes;
        if (!m68k_in_mem(ctx, mmask, mask_bytes))
            return 0;
        mask = (PLANEPTR)(ctx->mem + mmask);
    }
    rp_areaptrn_in(ctx, THUNK_A(1), rp, &pat);
    BltPattern(rp, mask, xMin, yMin, xMax, yMax, byteCnt);
    rp_areaptrn_out(rp, &pat);
    return 0;
}

/* graphics -246: Draw(A1=rp, D0=x, D1=y) */
static IPTR thunk_gfx_Draw(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    Draw(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -54: TextLength(A1=rp, A0=string, D0=count) */
static IPTR thunk_gfx_TextLength(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    CONST_STRPTR str = (CONST_STRPTR)THUNK_PTR(0);
    return (IPTR)TextLength(rp, str, (ULONG)THUNK_D(0));
}

/* graphics -894: SetABPenDrMd(A1=rp, D0=apen, D1=bpen, D2=mode) */
static IPTR thunk_gfx_SetABPenDrMd(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    SetABPenDrMd(rp, THUNK_D(0), THUNK_D(1), THUNK_D(2));
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -66: SetFont(A1=rp, A0=font) */
static IPTR thunk_gfx_SetFont(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    struct TextFont *font = (struct TextFont *)THUNK_PTR(0);
    SetFont(rp, font);
    rp_state_out(ctx, THUNK_A(1), rp, TRUE);
    return 0;
}

/* graphics -396: ScrollRaster(A1=rp, D0=dx, D1=dy, D2=xMin, D3=yMin, D4=xMax, D5=yMax) */
static IPTR thunk_gfx_ScrollRaster(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    ScrollRaster(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1),
                 (WORD)THUNK_D(2), (WORD)THUNK_D(3),
                 (WORD)THUNK_D(4), (WORD)THUNK_D(5));
    return 0;
}

/* ── Intuition manual thunks (shadow struct) ── */

/* -330: IntuiTextLength(A0=itext) -> D0=width */
static IPTR thunk_intuition_IntuiTextLength(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m68k_it = THUNK_A(0);
    struct IntuiText it;
    LONG w;
    if (!m68k_it) return 0;
    memset(&it, 0, sizeof(it));
    translate_intuitext(ctx, m68k_it, &it, 1);
    w = IntuiTextLength(&it);
    free_intuitext_chain(&it);
    return (IPTR)(ULONG)w;
}

/* -216: PrintIText(A0=rp, A1=itext, D0=left, D1=top) */
static IPTR thunk_intuition_PrintIText(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(0));
    ULONG m68k_it = THUNK_A(1);
    struct IntuiText it;
    if (!rp || !m68k_it) return 0;
    memset(&it, 0, sizeof(it));
    translate_intuitext(ctx, m68k_it, &it, 16);
    PrintIText(rp, &it, (LONG)THUNK_D(0), (LONG)THUNK_D(1));
    free_intuitext_chain(&it);
    return 0;
}

/* -726: FindDisplayInfo(D0=ID) -> D0=handle. The handle is a native pointer:
   hand the m68k side an opaque table entry. */
static IPTR thunk_graphics_FindDisplayInfo_h(struct M68KEmuContext *ctx, void *cpu)
{
    DisplayInfoHandle h = FindDisplayInfo(THUNK_D(0));
    return h ? (IPTR)m68k_bptr_out(ctx, (BPTR)h) : 0;
}

/* -756: GetDisplayInfoData(A0=handle, A1=buf, D0=size, D1=tagID, D2=ID) -> D0=bytes
   The native structs differ in alignment and reserved-field width from the
   m68k ones; copy field by field. */
static IPTR thunk_graphics_GetDisplayInfoData_m(struct M68KEmuContext *ctx, void *cpu)
{
    DisplayInfoHandle h = THUNK_A(0) ? (DisplayInfoHandle)m68k_bptr_in(ctx, THUNK_A(0)) : NULL;
    ULONG buf = THUNK_A(1), size = THUNK_D(0), tag = THUNK_D(1), id = THUNK_D(2);
    union { struct DisplayInfo di; struct DimensionInfo dm; struct NameInfo ni; UBYTE raw[512]; } u;
    ULONG got, out = 0, i;

    if (!buf) return 0;
    memset(&u, 0, sizeof(u));
    got = GetDisplayInfoData(h, u.raw, sizeof(u), tag, id);
    if (tag == DTAG_MNTR)
    {
        /* MonitorInfo without the MonitorSpec pointer. The timing is PAL,
           the rate of the emulator's own vertical blank: programs time
           themselves by VBLs and turn rows x colour clocks into Hz */
        for (i = 0; i < 96 && i < size; i++)
            ctx->mem[buf + i] = 0;
        if (size >= 16)
        {
            m68k_write32(ctx, buf + 0, DTAG_MNTR);
            m68k_write32(ctx, buf + 4, got ? u.di.Header.DisplayID : id);
            m68k_write32(ctx, buf + 12, 96);
        }
        if (size >= 40)
        {
            m68k_write16(ctx, buf + 20, 0x81);     /* ViewPosition */
            m68k_write16(ctx, buf + 22, 0x2c);
            m68k_write16(ctx, buf + 24, 22);       /* ViewResolution */
            m68k_write16(ctx, buf + 26, 22);
            m68k_write16(ctx, buf + 36, 312);      /* TotalRows */
            m68k_write16(ctx, buf + 38, 227);      /* TotalColorClocks */
        }
        if (size >= 44)
        {
            m68k_write16(ctx, buf + 40, 29);       /* MinRow */
            m68k_write16(ctx, buf + 42, MCOMPAT_MIXED);
        }
        return size < 96 ? size : 96;
    }
    if (!got) return 0;

#define W16(o, v) do { if ((o) + 2 <= size) m68k_write16(ctx, buf + (o), (UWORD)(v)); } while (0)
#define W32(o, v) do { if ((o) + 4 <= size) m68k_write32(ctx, buf + (o), (ULONG)(v)); } while (0)
    W32(0, u.di.Header.StructID); W32(4, u.di.Header.DisplayID);
    W32(8, u.di.Header.SkipID);   W32(12, u.di.Header.Length);
    switch (tag)
    {
    case DTAG_DISP:
        W16(16, u.di.NotAvailable); W32(18, u.di.PropertyFlags);
        W16(22, u.di.Resolution.x); W16(24, u.di.Resolution.y);
        W16(26, u.di.PixelSpeed); W16(28, u.di.NumStdSprites); W16(30, u.di.PaletteRange);
        W16(32, u.di.SpriteResolution.x); W16(34, u.di.SpriteResolution.y);
        if (43 <= size) { ctx->mem[buf + 40] = u.di.RedBits; ctx->mem[buf + 41] = u.di.GreenBits; ctx->mem[buf + 42] = u.di.BlueBits; }
        out = 56;
        break;
    case DTAG_DIMS:
    {
        const struct Rectangle *r[5] = { &u.dm.Nominal, &u.dm.MaxOScan, &u.dm.VideoOScan, &u.dm.TxtOScan, &u.dm.StdOScan };
        W16(16, u.dm.MaxDepth); W16(18, u.dm.MinRasterWidth); W16(20, u.dm.MinRasterHeight);
        W16(22, u.dm.MaxRasterWidth); W16(24, u.dm.MaxRasterHeight);
        for (i = 0; i < 5; i++)
        {
            W16(26 + i * 8, r[i]->MinX); W16(28 + i * 8, r[i]->MinY);
            W16(30 + i * 8, r[i]->MaxX); W16(32 + i * 8, r[i]->MaxY);
        }
        out = 88;
        break;
    }
    case DTAG_NAME:
        for (i = 0; i < DISPLAYNAMELEN && 16 + i < size; i++)
            ctx->mem[buf + 16 + i] = u.ni.Name[i];
        out = 56;
        break;
    default:
        return 0;                       /* VecInfo carries pointers: not offered */
    }
#undef W16
#undef W32
    return out < size ? out : size;
}


/* ── struct Image / struct Border: m68k layout with big-endian planar data
   and coordinate words, translated into native copies for one draw call ── */
static struct Image *image_from_m68k(struct M68KEmuContext *ctx, ULONG mi, int depth_left)
{
    struct Image *im;
    ULONG data, words, planes, i;

    if (!mi || depth_left <= 0) return NULL;
    im = AllocMem(sizeof(struct Image), MEMF_CLEAR);
    if (!im) return NULL;
    im->LeftEdge   = (WORD)m68k_read16(ctx, mi + 0);
    im->TopEdge    = (WORD)m68k_read16(ctx, mi + 2);
    im->Width      = (WORD)m68k_read16(ctx, mi + 4);
    im->Height     = (WORD)m68k_read16(ctx, mi + 6);
    im->Depth      = (WORD)m68k_read16(ctx, mi + 8);
    im->PlanePick  = ctx->mem[mi + 14];
    im->PlaneOnOff = ctx->mem[mi + 15];
    data = m68k_read32(ctx, mi + 10);
    planes = (ULONG)(im->Depth > 0 ? im->Depth : 0);        /* ImageData holds Depth planes */
    words = (ULONG)((im->Width + 15) / 16) * (ULONG)im->Height * planes;
    if (data && words && words < 0x100000)
    {
        UWORD *copy = m68k_in_mem(ctx, data, words * 2) ? AllocMem(words * 2 + 2, MEMF_ANY) : NULL;
        if (copy)
        {
            for (i = 0; i < words; i++)
                copy[i] = AROS_WORD2BE(m68k_read16(ctx, data + i * 2));
            copy[words] = 0;
            im->ImageData = copy;
        }
    }
    if (ctx->trace_calls && ctx->chipset.cia_trace < 40)
    {
        ctx->chipset.cia_trace++;
        bug("[m68kemu] Image %08lx: %d,%d %dx%d depth %d pick %02x onoff %02x data %08lx words %lu: %04x %04x %04x %04x\n",
            (unsigned long)mi, im->LeftEdge, im->TopEdge, im->Width, im->Height, im->Depth, im->PlanePick, im->PlaneOnOff,
            (unsigned long)data, (unsigned long)words,
            data ? m68k_read16(ctx, data) : 0, data ? m68k_read16(ctx, data + 2) : 0,
            data ? m68k_read16(ctx, data + 4) : 0, data ? m68k_read16(ctx, data + 6) : 0);
    }
    im->NextImage = image_from_m68k(ctx, m68k_read32(ctx, mi + 16), depth_left - 1);
    return im;
}

static void image_free(struct Image *im)
{
    while (im)
    {
        struct Image *next = im->NextImage;
        ULONG planes = (ULONG)(im->Depth > 0 ? im->Depth : 0);
        if (im->ImageData)
            FreeMem(im->ImageData, (ULONG)((im->Width + 15) / 16) * (ULONG)im->Height * planes * 2 + 2);
        FreeMem(im, sizeof(struct Image));
        im = next;
    }
}

/* plain images handed to native classes live as long as the program */
APTR m68k_image_cached(struct M68KEmuContext *ctx, ULONG mi)
{
    struct Image *im;
    int i, free_i = -1;

    for (i = 0; i < 64; i++)
    {
        if (ctx->imgcache[i].m68k == mi && mi) return ctx->imgcache[i].native;
        if (!ctx->imgcache[i].m68k && free_i < 0) free_i = i;
    }
    if (free_i < 0 || !(im = image_from_m68k(ctx, mi, 16)))
        return NULL;
    ctx->imgcache[free_i].m68k = mi;
    ctx->imgcache[free_i].native = im;
    return im;
}

void m68k_image_cache_free(struct M68KEmuContext *ctx)
{
    for (int i = 0; i < 64; i++)
        if (ctx->imgcache[i].native)
            image_free(ctx->imgcache[i].native);
}

static struct Border *border_from_m68k(struct M68KEmuContext *ctx, ULONG mb, int depth_left)
{
    struct Border *b;
    ULONG xy, i;

    if (!mb || depth_left <= 0) return NULL;
    b = AllocMem(sizeof(struct Border), MEMF_CLEAR);
    if (!b) return NULL;
    b->LeftEdge = (WORD)m68k_read16(ctx, mb + 0);
    b->TopEdge  = (WORD)m68k_read16(ctx, mb + 2);
    b->FrontPen = ctx->mem[mb + 4];
    b->BackPen  = ctx->mem[mb + 5];
    b->DrawMode = ctx->mem[mb + 6];
    b->Count    = ctx->mem[mb + 7];
    xy = m68k_read32(ctx, mb + 8);
    if (xy && b->Count)
    {
        WORD *pts = AllocMem((ULONG)b->Count * 4, MEMF_ANY);
        if (pts)
        {
            for (i = 0; i < (ULONG)b->Count * 2; i++)
                pts[i] = (WORD)m68k_read16(ctx, xy + i * 2);
            b->XY = pts;
        }
    }
    b->NextBorder = border_from_m68k(ctx, m68k_read32(ctx, mb + 12), depth_left - 1);
    return b;
}

static void border_free(struct Border *b)
{
    while (b)
    {
        struct Border *next = b->NextBorder;
        if (b->XY) FreeMem(b->XY, (ULONG)b->Count * 4);
        FreeMem(b, sizeof(struct Border));
        b = next;
    }
}

/* -114: DrawImage(A0=rp, A1=image, D0=left, D1=top) */
static IPTR thunk_intuition_DrawImage(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(0));
    struct Image *im;
    if (rp && (im = shadow_lookup(ctx, THUNK_A(1))))
    {
        DrawImage(rp, im, (LONG)THUNK_D(0), (LONG)THUNK_D(1));
        return 0;
    }
    im = rp ? image_from_m68k(ctx, THUNK_A(1), 64) : NULL;
    if (im) { DrawImage(rp, im, (LONG)THUNK_D(0), (LONG)THUNK_D(1)); image_free(im); }
    return 0;
}

/* -624: PointInImage(D0=point, A0=image) -> D0=BOOL. No image counts as a hit. */
static IPTR thunk_intuition_PointInImage_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mi = THUNK_A(0);
    struct Image *im;
    BOOL result;

    if (!mi)
        return TRUE;
    if ((im = shadow_lookup(ctx, mi)))
        return PointInImage(THUNK_D(0), im);
    if (!(im = image_from_m68k(ctx, mi, 64)))
        return FALSE;
    result = PointInImage(THUNK_D(0), im);
    image_free(im);
    return result;
}

/* -630: EraseImage(A0=rp, A1=image, D0=left, D1=top) */
static IPTR thunk_intuition_EraseImage_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(0));
    struct Image *im;

    if (!rp || !THUNK_A(1))
        return 0;
    if ((im = shadow_lookup(ctx, THUNK_A(1))))
        EraseImage(rp, im, (LONG)THUNK_D(0), (LONG)THUNK_D(1));
    else if ((im = image_from_m68k(ctx, THUNK_A(1), 64)))
    {
        EraseImage(rp, im, (LONG)THUNK_D(0), (LONG)THUNK_D(1));
        image_free(im);
    }
    return 0;
}

/* -108: DrawBorder(A0=rp, A1=border, D0=left, D1=top) */
static IPTR thunk_intuition_DrawBorder(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(0));
    struct Border *b = rp ? border_from_m68k(ctx, THUNK_A(1), 64) : NULL;
    if (b) { DrawBorder(rp, b, (LONG)THUNK_D(0), (LONG)THUNK_D(1)); border_free(b); }
    return 0;
}


/* ── Gadgets: m68k struct Gadget (44 bytes, big-endian, 32-bit pointers)
   translated into native copies that live as long as the gadget is in a
   window. The map lets IntuiMessage.IAddress name the program's own gadget
   and lets later calls (RefreshGList, ModifyProp, RemoveGList) find the copy. ── */
#define M68K_GAD_NEXT      0
#define M68K_GAD_LEFT      4
#define M68K_GAD_TOP       6
#define M68K_GAD_WIDTH     8
#define M68K_GAD_HEIGHT    10
#define M68K_GAD_FLAGS     12
#define M68K_GAD_ACTIV     14
#define M68K_GAD_TYPE      16
#define M68K_GAD_RENDER    18
#define M68K_GAD_SELRENDER 22
#define M68K_GAD_TEXT      26
#define M68K_GAD_SPECIAL   34
#define M68K_GAD_ID        38
#define M68K_GAD_USERDATA  40

static struct Gadget *gadget_native(struct M68KEmuContext *ctx, ULONG mg)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].m68k == mg) return (struct Gadget *)ctx->gadmap[i].native;
    return NULL;
}

static void gt_generic_in(struct M68KEmuContext *ctx, ULONG mg);

static struct Gadget *gt_gadget_native(struct M68KEmuContext *ctx, ULONG mg)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].m68k == mg && ctx->gadmap[i].gt) return (struct Gadget *)ctx->gadmap[i].native;
    return NULL;
}

static ULONG gadget_m68k(struct M68KEmuContext *ctx, APTR native)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].native == native) return ctx->gadmap[i].m68k;
    return 0;
}

static APTR gadget_render_from_m68k(struct M68KEmuContext *ctx, ULONG mr, BOOL image)
{
    if (!mr) return NULL;
    return image ? (APTR)image_from_m68k(ctx, mr, 64) : (APTR)border_from_m68k(ctx, mr, 64);
}

static void gadget_free_one(struct Gadget *g)
{
    BOOL img = (g->Flags & GFLG_GADGIMAGE) != 0;
    if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_PROPGADGET)
    {
        if (g->GadgetRender) FreeMem(g->GadgetRender, sizeof(struct Image));
        if (g->SpecialInfo) FreeMem(g->SpecialInfo, sizeof(struct PropInfo));
    }
    else
    {
        if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_STRGADGET && g->SpecialInfo)
            FreeMem(g->SpecialInfo, sizeof(struct StringInfo));
        if (g->GadgetRender) { if (img) image_free(g->GadgetRender); else border_free(g->GadgetRender); }
        if (g->SelectRender) { if (g->Flags & GFLG_GADGHIMAGE) image_free(g->SelectRender); else border_free(g->SelectRender); }
    }
    if (g->GadgetText) { free_intuitext_chain(g->GadgetText); FreeMem(g->GadgetText, sizeof(struct IntuiText)); }
    FreeMem(g, sizeof(struct Gadget));
}

static void gadget_unmap(struct M68KEmuContext *ctx, APTR native)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].native == native)
        {
            if (ctx->gadmap[i].gt) return;      /* FreeGadgets frees it */
            gadget_free_one((struct Gadget *)native);
            ctx->gadmap[i] = ctx->gadmap[--ctx->num_gadmap];
            return;
        }
}

/* A group starts at its first native child and ends at the gadget with
   the mirror. Only the two ends are used as list arguments. Keep address
   translation (in particular IAddress) separate from list translation. */
static ULONG gadget_index(const struct M68KEmuContext *ctx, const struct Gadget *g)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].native == g || ctx->gadmap[i].first == g)
            break;
    return i;
}

static struct Gadget *gadget_first(const struct M68KEmuContext *ctx, const struct Gadget *g)
{
    ULONG i = gadget_index(ctx, g);
    if (i == ctx->num_gadmap) return NULL;
    return ctx->gadmap[i].first ? ctx->gadmap[i].first : (struct Gadget *)ctx->gadmap[i].native;
}

/* Convert a count or a position in either direction. A system gadget
   still takes one position. Leave negative counts and append alone. */
static LONG gadget_units(const struct M68KEmuContext *ctx, const struct Gadget *g, LONG n, BOOL to_native)
{
    LONG result = n;
    if (n == (UWORD)-1) return n;
    for (ULONG guard = 0; g && n > 0 && guard < M68KEMU_MAX_GADGETS; guard++)
    {
        ULONG i = gadget_index(ctx, g);
        if (i < ctx->num_gadmap && ctx->gadmap[i].first == g)
        {
            LONG extra = ctx->gadmap[i].children;
            result += to_native ? extra : -extra;
            if (!to_native) n -= extra;
            g = (const struct Gadget *)ctx->gadmap[i].native;
        }
        n--;
        g = g->NextGadget;
    }
    /* Positive counts are WORDs. An oversized request already covers the
       entire list and must not wrap into a negative count. */
    return to_native && result > 0x7fff ? 0x7fff : result;
}

/* Translate up to n gadgets of an m68k list (n < 0: all), linked natively */
static struct Gadget *gadgets_from_m68k(struct M68KEmuContext *ctx, ULONG mg, LONG n)
{
    struct Gadget *first = NULL, *prev = NULL;
    UBYTE seen[M68KEMU_MAX_GADGETS] = { 0 };

    for (ULONG guard = 0; mg && n != 0 && guard < M68KEMU_MAX_GADGETS; guard++)
    {
        struct Gadget *g = gadget_native(ctx, mg), *head;
        ULONG i;
        if (!g)
        {
            UWORD type;
            if (ctx->num_gadmap >= M68KEMU_MAX_GADGETS) break;
            g = AllocMem(sizeof(struct Gadget), MEMF_CLEAR);
            if (!g) break;
            g->LeftEdge   = (WORD)m68k_read16(ctx, mg + M68K_GAD_LEFT);
            g->TopEdge    = (WORD)m68k_read16(ctx, mg + M68K_GAD_TOP);
            g->Width      = (WORD)m68k_read16(ctx, mg + M68K_GAD_WIDTH);
            g->Height     = (WORD)m68k_read16(ctx, mg + M68K_GAD_HEIGHT);
            g->Flags      = m68k_read16(ctx, mg + M68K_GAD_FLAGS);
            g->Activation = m68k_read16(ctx, mg + M68K_GAD_ACTIV);
            g->GadgetType = type = m68k_read16(ctx, mg + M68K_GAD_TYPE);
            g->GadgetID   = m68k_read16(ctx, mg + M68K_GAD_ID);
            g->UserData   = (APTR)(IPTR)m68k_read32(ctx, mg + M68K_GAD_USERDATA);
            if ((type & GTYP_GTYPEMASK) == GTYP_PROPGADGET)
            {
                ULONG mp = m68k_read32(ctx, mg + M68K_GAD_SPECIAL);
                struct PropInfo *pi = AllocMem(sizeof(struct PropInfo), MEMF_CLEAR);
                struct Image *knob = AllocMem(sizeof(struct Image), MEMF_CLEAR);
                if (pi && mp)
                {
                    pi->Flags = m68k_read16(ctx, mp + 0);
                    pi->HorizPot = m68k_read16(ctx, mp + 2);  pi->VertPot = m68k_read16(ctx, mp + 4);
                    pi->HorizBody = m68k_read16(ctx, mp + 6); pi->VertBody = m68k_read16(ctx, mp + 8);
                }
                if (pi) pi->Flags |= AUTOKNOB;               /* the program's knob image is m68k data */
                g->SpecialInfo = pi;
                g->GadgetRender = knob;
                g->Flags &= ~GFLG_GADGIMAGE;
                g->Flags |= GFLG_GADGIMAGE;                  /* AUTOKNOB wants an Image buffer */
            }
            else
            {
                g->GadgetRender = gadget_render_from_m68k(ctx, m68k_read32(ctx, mg + M68K_GAD_RENDER), (g->Flags & GFLG_GADGIMAGE) != 0);
                if ((g->Flags & GFLG_GADGHIGHBITS) == GFLG_GADGHIMAGE)
                    g->SelectRender = gadget_render_from_m68k(ctx, m68k_read32(ctx, mg + M68K_GAD_SELRENDER), (g->Flags & GFLG_GADGIMAGE) != 0);
                if ((type & GTYP_GTYPEMASK) == GTYP_STRGADGET)
                {
                    ULONG msi = m68k_read32(ctx, mg + M68K_GAD_SPECIAL);
                    struct StringInfo *si = AllocMem(sizeof(struct StringInfo), MEMF_CLEAR);
                    if (si && msi)
                    {
                        ULONG mbuf = m68k_read32(ctx, msi + M68K_SI_BUFFER);
                        ULONG mundo = m68k_read32(ctx, msi + M68K_SI_UNDOBUFFER);
                        si->MaxChars   = (WORD)m68k_read16(ctx, msi + M68K_SI_MAXCHARS);
                        if (si->MaxChars > 0 && m68k_in_mem(ctx, mbuf, si->MaxChars))
                            si->Buffer = ctx->mem + mbuf;
                        if (si->Buffer && m68k_in_mem(ctx, mundo, si->MaxChars))
                            si->UndoBuffer = ctx->mem + mundo;
                        si->BufferPos  = (WORD)m68k_read16(ctx, msi + M68K_SI_BUFFERPOS);
                        si->DispPos    = (WORD)m68k_read16(ctx, msi + M68K_SI_DISPPOS);
                        si->UndoPos    = (WORD)m68k_read16(ctx, msi + M68K_SI_UNDOPOS);
                        si->NumChars   = (WORD)m68k_read16(ctx, msi + M68K_SI_NUMCHARS);
                        si->DispCount  = (WORD)m68k_read16(ctx, msi + M68K_SI_DISPCOUNT);
                        si->CLeft      = (WORD)m68k_read16(ctx, msi + M68K_SI_CLEFT);
                        si->CTop       = (WORD)m68k_read16(ctx, msi + M68K_SI_CTOP);
                        si->LongInt    = (LONG)m68k_read32(ctx, msi + M68K_SI_LONGINT);
                    }
                    if (si && !si->Buffer)
                    {
                        FreeMem(si, sizeof(struct StringInfo));
                        si = NULL;
                    }
                    g->SpecialInfo = si;
                    /* a 68k StringExtend is not translated: clear both bits that announce one */
                    g->Flags &= ~GFLG_STRINGEXTEND;
                    g->Activation &= ~GACT_STRINGEXTEND;
                    if (!si)
                        g->GadgetType = (g->GadgetType & ~GTYP_GTYPEMASK) | GTYP_BOOLGADGET;
                }
            }
            {
                ULONG mt = m68k_read32(ctx, mg + M68K_GAD_TEXT);
                if (mt)
                {
                    struct IntuiText *it = AllocMem(sizeof(struct IntuiText), MEMF_CLEAR);
                    if (it) translate_intuitext(ctx, mt, it, 16);
                    g->GadgetText = it;
                }
            }
            ctx->gadmap[ctx->num_gadmap].m68k = mg;
            ctx->gadmap[ctx->num_gadmap].native = g;
            ctx->gadmap[ctx->num_gadmap].first = NULL;
            ctx->gadmap[ctx->num_gadmap].children = 0;
            ctx->gadmap[ctx->num_gadmap].gt = 0;
            ctx->gadmap[ctx->num_gadmap].msi = 0;
            ctx->gadmap[ctx->num_gadmap].msi_maxc = 0;
            ctx->gadmap[ctx->num_gadmap].msi_buffer = NULL;
            ctx->gadmap[ctx->num_gadmap].msi_undo = NULL;
            ctx->num_gadmap++;
            if (ctx->trace_calls)
                bug("[m68kemu] Gadget %08lx id %u type %04x act %04x flags %04x at %d,%d %dx%d render %p text %p\n",
                    (unsigned long)mg, g->GadgetID, g->GadgetType, g->Activation, g->Flags,
                    g->LeftEdge, g->TopEdge, g->Width, g->Height, g->GadgetRender, g->GadgetText);
        }
        i = gadget_index(ctx, g);
        if (i == ctx->num_gadmap || seen[i]) break;
        seen[i] = 1;
        g->NextGadget = NULL;
        head = ctx->gadmap[i].first ? ctx->gadmap[i].first : g;
        if (prev) prev->NextGadget = head;
        else first = head;
        prev = g;
        if (n > 0) n--;
        mg = m68k_read32(ctx, mg + M68K_GAD_NEXT);
    }
    return first;
}

/* Classic m68k Requester: 112 bytes, with two-byte alignment. */
#define M68K_REQ_SIZE       112
#define M68K_REQ_LEFT        4
#define M68K_REQ_TOP         6
#define M68K_REQ_WIDTH       8
#define M68K_REQ_HEIGHT     10
#define M68K_REQ_RELLEFT    12
#define M68K_REQ_RELTOP     14
#define M68K_REQ_GADGET     16
#define M68K_REQ_BORDER     20
#define M68K_REQ_TEXT       24
#define M68K_REQ_FLAGS      28
#define M68K_REQ_BACKFILL   30
#define M68K_REQ_LAYER      32
#define M68K_REQ_WINDOW     72
#define SHADOW_CLASSIC_REQUESTER 400

struct M68KClassicRequester
{
    struct Requester native;
    struct Window *owner;
    ULONG guest_window;  /* key for cleanup after CloseWindow */
    BOOL ended;          /* the end was waited for, the last state copied back */
    ULONG num_gadgets;
    ULONG *sources;      /* what it was built from, see requester_sources() */
};

/* The fields of the program's Requester and Gadgets a twin was built from
   and a showing does not read again: pointers its converted texts,
   borders, images, PropInfo and StringInfo come from (a native StringInfo
   edits the program's Buffer in place), and the gadget kinds and render
   flags that tell how they were converted. Two for the requester, nine
   per gadget. */
#define REQ_SOURCES(gadgets) (2 + 9 * (gadgets))

static BOOL requester_source(ULONG *s, ULONG *n, ULONG v, BOOL store)
{
    if (store)
        s[*n] = v;
    return s[(*n)++] == v;
}

/* Store the sources of the program's Requester m, or tell whether they are
   still those stored. Its gadget list must be the twin's one. */
static BOOL requester_sources(struct M68KEmuContext *ctx, ULONG m, ULONG *s, ULONG gadgets, BOOL store)
{
    ULONG n = 0, mg = m68k_read32(ctx, m + M68K_REQ_GADGET);
    BOOL same = requester_source(s, &n, m68k_read32(ctx, m + M68K_REQ_TEXT), store) &
                requester_source(s, &n, m68k_read32(ctx, m + M68K_REQ_BORDER), store);

    for (; mg && gadgets--; mg = m68k_read32(ctx, mg + M68K_GAD_NEXT))
    {
        UWORD type = m68k_read16(ctx, mg + M68K_GAD_TYPE) & GTYP_GTYPEMASK;
        ULONG msi = m68k_read32(ctx, mg + M68K_GAD_SPECIAL);
        BOOL str = type == GTYP_STRGADGET && msi;
        same &= requester_source(s, &n, type, store);
        same &= requester_source(s, &n, m68k_read16(ctx, mg + M68K_GAD_FLAGS) &
                                 (GFLG_GADGIMAGE | GFLG_GADGHIGHBITS), store);
        same &= requester_source(s, &n, msi, store);
        same &= requester_source(s, &n, m68k_read32(ctx, mg + M68K_GAD_TEXT), store);
        same &= requester_source(s, &n, m68k_read32(ctx, mg + M68K_GAD_RENDER), store);
        same &= requester_source(s, &n, m68k_read32(ctx, mg + M68K_GAD_SELRENDER), store);
        same &= requester_source(s, &n, str ? m68k_read32(ctx, msi + M68K_SI_BUFFER) : 0, store);
        same &= requester_source(s, &n, str ? m68k_read32(ctx, msi + M68K_SI_UNDOBUFFER) : 0, store);
        same &= requester_source(s, &n, str ? m68k_read16(ctx, msi + M68K_SI_MAXCHARS) : 0, store);
    }
    return same;
}

static BOOL requester_in_mem(struct M68KEmuContext *ctx, ULONG m)
{
    return !(m & 1) && m68k_in_mem(ctx, m, M68K_REQ_SIZE) &&
        (!ctx->low_guard || m >= M68KEMU_VECTORS_SIZE) &&
        (m >= M68KEMU_ROM_END || m + M68K_REQ_SIZE <= M68KEMU_ROM_BASE);
}

static struct Window *requester_window(struct M68KEmuContext *ctx, ULONG mw)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mw && ctx->shadow_map[i].type == 1)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

/* The twin of a program's Requester, or NULL */
static struct M68KClassicRequester *requester_twin(struct M68KEmuContext *ctx, ULONG m)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m &&
            ctx->shadow_map[i].type == SHADOW_CLASSIC_REQUESTER)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

/* The requester argument of a gadget call: the twin of the program's
   Requester, or NULL for none. An ended twin kept for queued messages is
   passed as it is, as native passes an ended requester; once a twin is
   freed its gadgets are no longer mapped, and the call does nothing. */
static struct Requester *requester_of_call(struct M68KEmuContext *ctx, ULONG m)
{
    struct M68KClassicRequester *twin = m && ctx->num_requesters ? requester_twin(ctx, m) : NULL;
    return twin ? &twin->native : NULL;
}

static void requester_free(struct M68KEmuContext *ctx, struct Requester *r)
{
    struct Gadget *g = r->ReqGadget;
    while (g)
    {
        struct Gadget *next = g->NextGadget;
        gadget_unmap(ctx, g);
        g = next;
    }
    border_free(r->ReqBorder);
    if (r->ReqText)
    {
        free_intuitext_chain(r->ReqText);
        FreeMem(r->ReqText, sizeof(*r->ReqText));
    }
    if (((struct M68KClassicRequester *)r)->sources)
        FreeMem(((struct M68KClassicRequester *)r)->sources,
                REQ_SOURCES(((struct M68KClassicRequester *)r)->num_gadgets) * sizeof(ULONG));
    FreeMem(r, sizeof(struct M68KClassicRequester));
}

static void requester_remove(struct M68KEmuContext *ctx, UWORD i)
{
    struct Requester *r = ctx->shadow_map[i].native_ptr;
    if (((struct M68KClassicRequester *)r)->ended)
        ctx->num_ended_requesters--;
    shadow_remove(ctx, ctx->shadow_map[i].m68k_addr);
    ctx->num_requesters--;
    requester_free(ctx, r);
}

static void requester_release(struct M68KEmuContext *ctx, struct Requester *r)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == SHADOW_CLASSIC_REQUESTER &&
            ctx->shadow_map[i].native_ptr == r)
        {
            requester_remove(ctx, i);
            return;
        }
}

/* Wait until the input handler has finished the event in progress.
   EndRequest() runs as a synchronous action of the input handler; for a
   requester the window does not have it changes nothing (endrequest.c
   finds it neither as FirstRequest nor behind an OlderRequest link). It
   is not called on the twin itself, which may have been shown again. */
static void requester_wait_input(struct Window *w)
{
    struct Requester none = { 0 };
    EndRequest(&none, w);
}

/* Copy the last state of an ended twin back, once: what
   gadgets_sync_back() and gadget_strinfo_sync() write for its gadgets,
   and the Flags of the program's Requester. From then on the twin is
   ended: Intuition no longer writes to its gadgets, the copy back leaves
   the program's ones alone, and the program may free them. */
static void requester_end_state(struct M68KEmuContext *ctx, ULONG m, struct M68KClassicRequester *twin)
{
    for (struct Gadget *g = twin->native.ReqGadget; g; g = g->NextGadget)
    {
        ULONG mg = gadget_m68k(ctx, g), ms;
        if (!mg) continue;
        m68k_write16(ctx, mg + M68K_GAD_FLAGS, (UWORD)((m68k_read16(ctx, mg + M68K_GAD_FLAGS) & ~(GFLG_SELECTED | GFLG_DISABLED)) |
                                                      (g->Flags & (GFLG_SELECTED | GFLG_DISABLED))));
        if (!g->SpecialInfo || !(ms = m68k_read32(ctx, mg + M68K_GAD_SPECIAL)))
            continue;
        if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_PROPGADGET)
        {
            struct PropInfo *pi = g->SpecialInfo;
            m68k_write16(ctx, ms + 2, pi->HorizPot);  m68k_write16(ctx, ms + 4, pi->VertPot);
            m68k_write16(ctx, ms + 6, pi->HorizBody); m68k_write16(ctx, ms + 8, pi->VertBody);
        }
        else if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_STRGADGET)
        {
            struct StringInfo *si = g->SpecialInfo;
            m68k_write16(ctx, ms + M68K_SI_BUFFERPOS, (UWORD)si->BufferPos);
            m68k_write16(ctx, ms + M68K_SI_DISPPOS, (UWORD)si->DispPos);
            m68k_write16(ctx, ms + M68K_SI_UNDOPOS, (UWORD)si->UndoPos);
            m68k_write16(ctx, ms + M68K_SI_NUMCHARS, (UWORD)si->NumChars);
            m68k_write16(ctx, ms + M68K_SI_DISPCOUNT, (UWORD)si->DispCount);
            m68k_write32(ctx, ms + M68K_SI_LONGINT, (ULONG)si->LongInt);
        }
    }
    m68k_write16(ctx, m + M68K_REQ_FLAGS, twin->native.Flags);
    twin->ended = TRUE;
    ctx->num_ended_requesters++;
}

/* Whether a gadget is one of an ended twin's */
static BOOL requester_gadget_ended(struct M68KEmuContext *ctx, struct Gadget *g)
{
    if (!ctx->num_ended_requesters)
        return FALSE;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        struct M68KClassicRequester *twin = ctx->shadow_map[i].native_ptr;
        if (ctx->shadow_map[i].type != SHADOW_CLASSIC_REQUESTER || !twin->ended)
            continue;
        for (struct Gadget *rg = twin->native.ReqGadget; rg; rg = rg->NextGadget)
            if (rg == g)
                return TRUE;
    }
    return FALSE;
}

static BOOL requester_names_gadget(struct M68KClassicRequester *twin, struct IntuiMessage *im)
{
    if (im && im->IDCMPWindow == twin->owner)
        for (struct Gadget *g = twin->native.ReqGadget; g; g = g->NextGadget)
            if (im->IAddress == g) return TRUE;
    return FALSE;
}

/* Whether a message still waiting on the window's port names one of the
   twin's gadgets. Every window's WindowPort is Intuition's one reply
   port (openwindow.c), and Intuition frees each message that comes back
   there, so a message with that reply port is an IntuiMessage: only then
   are IDCMPWindow, which tells the windows sharing a UserPort apart, and
   IAddress read. Any other message is read up to mn_ReplyPort. The walk
   runs under Forbid(). On SMP builds Forbid() does not stop the other
   CPUs, whose PutMsg() links new messages into the list under the port's
   spinlock, so the walk also holds that lock for reading, as Intuition's
   own walks of a UserPort do (inputhandler.c). Nothing in the walk waits
   or calls out. */
static BOOL requester_named_by_queued(struct M68KEmuContext *ctx, struct M68KClassicRequester *twin)
{
    struct Window *w = twin->owner;
    struct MsgPort *port;
    struct Node *n;
    BOOL named = FALSE;
#if defined(__AROSEXEC_SMP__)
    APTR ExecLockBase = OpenResource((CONST_STRPTR)"execlock.resource");
#endif

    Forbid();
    if ((port = w->UserPort) && w->WindowPort)
    {
#if defined(__AROSEXEC_SMP__)
        if (ExecLockBase) ObtainLock(&port->mp_SpinLock, SPINLOCK_MODE_READ, 0);
#endif
        for (n = port->mp_MsgList.lh_Head; n->ln_Succ && !named; n = n->ln_Succ)
        {
            struct IntuiMessage *im = (struct IntuiMessage *)n;
            if (im->ExecMessage.mn_ReplyPort == w->WindowPort)
                named = requester_names_gadget(twin, im);
        }
#if defined(__AROSEXEC_SMP__)
        if (ExecLockBase) ReleaseLock(&port->mp_SpinLock, 0);
#endif
    }
    Permit();
    /* gadgets_sync_back can retire a requester before the copy is linked. */
    if (named || requester_names_gadget(twin, ctx->publishing)) return TRUE;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].idcmp_port && requester_names_gadget(twin, ctx->shadow_map[i].native_ptr))
            return TRUE;
    return FALSE;
}

/* A twin that is no longer shown and is not the window's double-menu
   requester: wait for the event that ended it (unless the caller's
   EndRequest() just did, or an earlier call), so every message of that
   event is queued, copy its last state back, and free it unless a queued
   message still names one of its gadgets. For a boolean ENDGADGET the
   input handler ends the requester before it sends the GADGETUP, and a
   double click on a button queues two GADGETUPs before the program ends
   the requester itself: those messages must still name the program's
   gadget. A kept twin goes on a later call of requesters_drop_ended(),
   without waiting again. Returns whether the twin was freed. */
static BOOL requester_retire(struct M68KEmuContext *ctx, UWORD i, BOOL wait)
{
    struct M68KClassicRequester *twin = ctx->shadow_map[i].native_ptr;
    if (!twin->ended)
    {
        /* A program can hold a layer or Intuition lock across the wait.
           Leave the final state to ordinary message conversion. */
        if (ctx->publishing) return FALSE;
        if (wait) requester_wait_input(twin->owner);
        requester_end_state(ctx, ctx->shadow_map[i].m68k_addr, twin);
    }
    if (requester_named_by_queued(ctx, twin))
        return FALSE;
    requester_remove(ctx, i);
    return TRUE;
}

static void requester_retire_native(struct M68KEmuContext *ctx, struct Requester *r)
{
    for (UWORD i = 0; r && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == SHADOW_CLASSIC_REQUESTER &&
            ctx->shadow_map[i].native_ptr == r)
        {
            requester_retire(ctx, i, TRUE);
            return;
        }
}

/* A requester can end inside Intuition, on a boolean or string ENDGADGET:
   every twin that is no longer active and is not a double-menu requester
   the window still has is retired, so later messages leave the program's
   gadgets alone (it may free them) and a later requester may use them. */
static void requesters_drop_ended(struct M68KEmuContext *ctx)
{
    if (!ctx->num_requesters)
        return;
    for (UWORD i = 0; i < ctx->num_shadows; )
    {
        struct M68KClassicRequester *twin = ctx->shadow_map[i].native_ptr;
        if (ctx->shadow_map[i].type == SHADOW_CLASSIC_REQUESTER &&
            !(twin->native.Flags & REQACTIVE) && twin->owner->DMRequest != &twin->native &&
            requester_retire(ctx, i, TRUE))
            continue;
        i++;
    }
}

/* The GADGETUP of a boolean or string ENDGADGET of a twin: the input
   handler ends the requester in that event, before it sends the message
   for a boolean gadget and after it for a string gadget. Waiting for the
   event first makes the state copied back with this message the last
   one, and the twin is dropped with it. If the requester is shown again
   by then (the user opened a double-menu requester again, or the program
   showed a kept twin again), the message is from the earlier showing and
   the requester stays. Other gadget kinds do not end a requester. */
static void requester_end_on_gadgetup(struct M68KEmuContext *ctx, struct IntuiMessage *imsg)
{
    if (ctx->publishing || !ctx->num_requesters || imsg->Class != IDCMP_GADGETUP || !imsg->IAddress)
        return;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        struct M68KClassicRequester *twin = ctx->shadow_map[i].native_ptr;
        if (ctx->shadow_map[i].type != SHADOW_CLASSIC_REQUESTER || twin->owner != imsg->IDCMPWindow)
            continue;
        for (struct Gadget *g = twin->native.ReqGadget; g; g = g->NextGadget)
            if (g == imsg->IAddress)
            {
                UWORD type = g->GadgetType & GTYP_GTYPEMASK;
                if (twin->ended || !(g->Activation & GACT_ENDGADGET) ||
                    (type != GTYP_BOOLGADGET && type != GTYP_STRGADGET))
                    return;
                requester_wait_input(twin->owner);
                if (!(twin->native.Flags & REQACTIVE) && twin->owner->DMRequest != &twin->native)
                    requester_end_state(ctx, ctx->shadow_map[i].m68k_addr, twin);
                return;
            }
    }
}

/* Request() or SetDMRequest() of a requester whose ended twin is kept for
   queued messages shows that twin again: its gadgets stay mapped, so the
   queued messages still name them. What a program changes between two
   showings is read again: the requester's position, size and flags, and
   its gadgets' position, size, selected and disabled flags, prop pots
   and string positions. The converted texts, borders, images, PropInfo
   and StringInfo stay those of the first showing: another window, a
   gadget list that is no longer the twin's, or any changed source (see
   requester_sources()), such as a new string Buffer, refuses it, since
   the queued messages still need the twin. */
static struct Requester *requester_show_again(struct M68KEmuContext *ctx, ULONG m, ULONG mw,
                                              struct Window *w, struct M68KClassicRequester *twin)
{
    struct Requester *r = &twin->native;
    struct Gadget *g = r->ReqGadget;
    ULONG mg = m68k_read32(ctx, m + M68K_REQ_GADGET);
    UWORD flags = m68k_read16(ctx, m + M68K_REQ_FLAGS);

    if (twin->owner != w || twin->guest_window != mw || (flags & (PREDRAWN | USEREQIMAGE)))
        return NULL;
    for (; g && mg; g = g->NextGadget, mg = m68k_read32(ctx, mg + M68K_GAD_NEXT))
        if (gadget_native(ctx, mg) != g)
            return NULL;
    if (g || mg || !requester_sources(ctx, m, twin->sources, twin->num_gadgets, FALSE))
        return NULL;
    r->LeftEdge = (WORD)m68k_read16(ctx, m + M68K_REQ_LEFT);
    r->TopEdge  = (WORD)m68k_read16(ctx, m + M68K_REQ_TOP);
    r->Width    = (WORD)m68k_read16(ctx, m + M68K_REQ_WIDTH);
    r->Height   = (WORD)m68k_read16(ctx, m + M68K_REQ_HEIGHT);
    r->RelLeft  = (WORD)m68k_read16(ctx, m + M68K_REQ_RELLEFT);
    r->RelTop   = (WORD)m68k_read16(ctx, m + M68K_REQ_RELTOP);
    r->Flags    = flags & ~REQACTIVE;
    r->BackFill = ctx->mem[m + M68K_REQ_BACKFILL];
    for (g = r->ReqGadget; g; g = g->NextGadget)
    {
        ULONG ms;
        mg = gadget_m68k(ctx, g);
        g->LeftEdge = (WORD)m68k_read16(ctx, mg + M68K_GAD_LEFT);
        g->TopEdge  = (WORD)m68k_read16(ctx, mg + M68K_GAD_TOP);
        g->Width    = (WORD)m68k_read16(ctx, mg + M68K_GAD_WIDTH);
        g->Height   = (WORD)m68k_read16(ctx, mg + M68K_GAD_HEIGHT);
        g->Flags    = (UWORD)((g->Flags & ~(GFLG_SELECTED | GFLG_DISABLED)) |
                              (m68k_read16(ctx, mg + M68K_GAD_FLAGS) & (GFLG_SELECTED | GFLG_DISABLED)));
        if (!g->SpecialInfo || !(ms = m68k_read32(ctx, mg + M68K_GAD_SPECIAL)))
            continue;
        if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_PROPGADGET)
        {
            struct PropInfo *pi = g->SpecialInfo;
            pi->Flags = m68k_read16(ctx, ms + 0) | AUTOKNOB;
            pi->HorizPot = m68k_read16(ctx, ms + 2);  pi->VertPot = m68k_read16(ctx, ms + 4);
            pi->HorizBody = m68k_read16(ctx, ms + 6); pi->VertBody = m68k_read16(ctx, ms + 8);
        }
        else if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_STRGADGET)
        {
            struct StringInfo *si = g->SpecialInfo;
            si->BufferPos = (WORD)m68k_read16(ctx, ms + M68K_SI_BUFFERPOS);
            si->DispPos   = (WORD)m68k_read16(ctx, ms + M68K_SI_DISPPOS);
            si->UndoPos   = (WORD)m68k_read16(ctx, ms + M68K_SI_UNDOPOS);
            si->NumChars  = (WORD)m68k_read16(ctx, ms + M68K_SI_NUMCHARS);
            si->DispCount = (WORD)m68k_read16(ctx, ms + M68K_SI_DISPCOUNT);
            si->LongInt   = (LONG)m68k_read32(ctx, ms + M68K_SI_LONGINT);
        }
    }
    twin->ended = FALSE;
    ctx->num_ended_requesters--;
    return r;
}

static void requesters_close_window(struct M68KEmuContext *ctx, ULONG mw)
{
    for (UWORD i = 0; i < ctx->num_shadows; )
    {
        struct M68KClassicRequester *twin = ctx->shadow_map[i].native_ptr;
        if (ctx->shadow_map[i].type == SHADOW_CLASSIC_REQUESTER && twin->guest_window == mw)
            requester_remove(ctx, i);
        else
            i++;
    }
}

static struct Requester *requester_create(struct M68KEmuContext *ctx, ULONG m, ULONG mw,
                                          struct Window *w)
{
    struct M68KClassicRequester *twin;
    struct Requester *r;
    ULONG mg, mb, mt, count = 0, mapped = ctx->num_gadmap;
    UWORD flags;

    if (!requester_in_mem(ctx, m) || shadow_lookup(ctx, m))
        return NULL;
    flags = m68k_read16(ctx, m + M68K_REQ_FLAGS);
    if (flags & (PREDRAWN | USEREQIMAGE))
        return NULL;

    mg = m68k_read32(ctx, m + M68K_REQ_GADGET);
    mb = m68k_read32(ctx, m + M68K_REQ_BORDER);
    mt = m68k_read32(ctx, m + M68K_REQ_TEXT);
    if ((mb && !m68k_in_mem(ctx, mb, 16)) ||
        (mt && !m68k_in_mem(ctx, mt, M68K_SIZEOF_INTUITEXT)))
        return NULL;
    /* The window converter relinks existing gadgets. A requester must own
       its copies, and Intuition must link them to the requester. */
    for (ULONG a = mg; a; a = m68k_read32(ctx, a + M68K_GAD_NEXT))
    {
        if (++count > M68KEMU_MAX_GADGETS - mapped ||
            !m68k_in_mem(ctx, a, M68K_GAD_USERDATA + 4) || gadget_native(ctx, a) ||
            (m68k_read16(ctx, a + M68K_GAD_TYPE) & GTYP_GTYPEMASK) == GTYP_CUSTOMGADGET)
            return NULL;
    }

    twin = AllocMem(sizeof(*twin), MEMF_CLEAR);
    if (!twin) return NULL;
    twin->owner = w;
    twin->guest_window = mw;
    twin->num_gadgets = count;
    if (!(twin->sources = AllocMem(REQ_SOURCES(count) * sizeof(ULONG), MEMF_ANY)))
    {
        FreeMem(twin, sizeof(*twin));
        return NULL;
    }
    requester_sources(ctx, m, twin->sources, count, TRUE);
    r = &twin->native;
    r->LeftEdge = (WORD)m68k_read16(ctx, m + M68K_REQ_LEFT);
    r->TopEdge  = (WORD)m68k_read16(ctx, m + M68K_REQ_TOP);
    r->Width    = (WORD)m68k_read16(ctx, m + M68K_REQ_WIDTH);
    r->Height   = (WORD)m68k_read16(ctx, m + M68K_REQ_HEIGHT);
    r->RelLeft  = (WORD)m68k_read16(ctx, m + M68K_REQ_RELLEFT);
    r->RelTop   = (WORD)m68k_read16(ctx, m + M68K_REQ_RELTOP);
    r->Flags    = flags & ~REQACTIVE;
    r->BackFill = ctx->mem[m + M68K_REQ_BACKFILL];
    r->ReqGadget = gadgets_from_m68k(ctx, mg, (LONG)count);
    if (ctx->num_gadmap - mapped != count)
        goto failed;
    for (struct Gadget *g = r->ReqGadget; g; g = g->NextGadget)
        g->GadgetType |= GTYP_REQGADGET;
    if (mb && !(r->ReqBorder = border_from_m68k(ctx, mb, 64)))
        goto failed;
    if (mt)
    {
        r->ReqText = AllocMem(sizeof(*r->ReqText), MEMF_CLEAR);
        if (!r->ReqText) goto failed;
        translate_intuitext(ctx, mt, r->ReqText, 16);
    }
    if (shadow_register(ctx, m, r, SHADOW_CLASSIC_REQUESTER))
    {
        ctx->num_requesters++;
        return r;
    }

failed:
    requester_free(ctx, r);
    return NULL;
}

static void requester_sync(struct M68KEmuContext *ctx, ULONG m, ULONG mw, struct Requester *r)
{
    m68k_write16(ctx, m + M68K_REQ_FLAGS, r->Flags);
    m68k_write16(ctx, m + M68K_REQ_LEFT, (UWORD)r->LeftEdge);
    m68k_write16(ctx, m + M68K_REQ_TOP, (UWORD)r->TopEdge);
    m68k_write32(ctx, m + M68K_REQ_WINDOW, r->RWindow ? mw : 0);
    m68k_write32(ctx, m + M68K_REQ_LAYER, 0);
}

/* -240: Request(A0=requester, A1=window) */
static IPTR thunk_intuition_Request_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), mw = THUNK_A(1);
    struct Window *w = requester_window(ctx, mw);
    struct M68KClassicRequester *twin;
    struct Requester *r;
    BOOL result, again;

    /* the program may show a requester an ENDGADGET ended, or one that
       shares its gadgets, before any message dropped the old twin. A
       twin still kept for queued messages is shown again; a requester
       that shares gadgets with a kept twin is refused until then. */
    requesters_drop_ended(ctx);
    if (!w) return FALSE;
    twin = requester_twin(ctx, m);
    again = twin && twin->ended;
    r = again ? requester_show_again(ctx, m, mw, w, twin) : requester_create(ctx, m, mw, w);
    if (!r) return FALSE;
    result = Request(r, w);
    requester_sync(ctx, m, mw, r);
    /* a twin shown again that is refused is retired again later */
    if (!result && !again) requester_release(ctx, r);
    return result;
}

/* -120: EndRequest(A0=requester, A1=window) */
static IPTR thunk_intuition_EndRequest_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), mw = THUNK_A(1);
    struct Window *w = requester_window(ctx, mw);

    if (!w || !requester_in_mem(ctx, m)) return 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m &&
            ctx->shadow_map[i].type == SHADOW_CLASSIC_REQUESTER)
        {
            struct M68KClassicRequester *twin = ctx->shadow_map[i].native_ptr;
            struct Requester *r = &twin->native;
            if (twin->guest_window != mw || twin->owner != w) break;
            EndRequest(r, w);
            requester_sync(ctx, m, mw, r);
            /* An installed double-menu requester can be opened again.
               EndRequest() has waited for the input handler. */
            if (w->DMRequest != r) requester_retire(ctx, i, FALSE);
            break;
        }
    return 0;
}

/* -258: SetDMRequest(A0=window, A1=requester) */
static IPTR thunk_intuition_SetDMRequest_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mw = THUNK_A(0);
    struct Window *w = requester_window(ctx, mw);
    struct M68KClassicRequester *twin;
    struct Requester *r, *old;
    BOOL result, again;

    requesters_drop_ended(ctx);
    if (!w) return FALSE;
    twin = requester_twin(ctx, THUNK_A(1));

    /* the requester the window already has: nothing to replace */
    if (twin && w->DMRequest == &twin->native)
        return !(twin->native.Flags & REQACTIVE);
    again = twin && twin->ended;
    r = again ? requester_show_again(ctx, THUNK_A(1), mw, w, twin) :
                requester_create(ctx, THUNK_A(1), mw, w);
    if (!r) return FALSE;
    old = w->DMRequest;
    result = SetDMRequest(w, r);
    if (result)
        requester_retire_native(ctx, old);
    else if (!again)
        requester_release(ctx, r);
    return result;
}

/* -48: ClearDMRequest(A0=window) */
static IPTR thunk_intuition_ClearDMRequest_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = requester_window(ctx, THUNK_A(0));
    struct Requester *old;
    BOOL result;

    if (!w) return FALSE;
    old = w->DMRequest;
    result = ClearDMRequest(w);
    if (result) requester_retire_native(ctx, old);
    return result;
}

/* Copy the state intuition changes (selected flag, prop pots) back */
static void gadgets_sync_back(struct M68KEmuContext *ctx)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
    {
        struct Gadget *g = (struct Gadget *)ctx->gadmap[i].native;
        ULONG mg = ctx->gadmap[i].m68k;
        if (requester_gadget_ended(ctx, g))
            continue;
        m68k_write16(ctx, mg + M68K_GAD_FLAGS, (UWORD)((m68k_read16(ctx, mg + M68K_GAD_FLAGS) & ~(GFLG_SELECTED | GFLG_DISABLED)) |
                                                      (g->Flags & (GFLG_SELECTED | GFLG_DISABLED))));
        if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_PROPGADGET && g->SpecialInfo)
        {
            ULONG mp = m68k_read32(ctx, mg + M68K_GAD_SPECIAL);
            struct PropInfo *pi = (struct PropInfo *)g->SpecialInfo;
            if (mp)
            {
                m68k_write16(ctx, mp + 2, pi->HorizPot);  m68k_write16(ctx, mp + 4, pi->VertPot);
                m68k_write16(ctx, mp + 6, pi->HorizBody); m68k_write16(ctx, mp + 8, pi->VertBody);
            }
        }
    }
    requesters_drop_ended(ctx);
}

/* Programs walk Window->FirstGadget themselves: link the mirrors of the
   window's gadgets in native order (system gadgets have none, left out) */
static void gadget_strinfo_sync(struct M68KEmuContext *ctx)
{
    ULONG i;
    for (i = 0; i < ctx->num_gadmap; i++)
    {
        struct Gadget *g = ctx->gadmap[i].native;
        struct StringInfo *si = g ? g->SpecialInfo : NULL;
        ULONG msi;
        if (ctx->gadmap[i].gt)
        {
            if (ctx->gadmap[i].msi)
                gt_strinfo_sync_one(ctx, i);
            continue;
        }
        if (!si || (g->GadgetType & GTYP_GTYPEMASK) != GTYP_STRGADGET ||
            requester_gadget_ended(ctx, g))
            continue;
        if (!(msi = m68k_read32(ctx, ctx->gadmap[i].m68k + M68K_GAD_SPECIAL)))
            continue;
        m68k_write16(ctx, msi + M68K_SI_BUFFERPOS, (UWORD)si->BufferPos);
        m68k_write16(ctx, msi + M68K_SI_DISPPOS, (UWORD)si->DispPos);
        m68k_write16(ctx, msi + M68K_SI_UNDOPOS, (UWORD)si->UndoPos);
        m68k_write16(ctx, msi + M68K_SI_NUMCHARS, (UWORD)si->NumChars);
        m68k_write16(ctx, msi + M68K_SI_DISPCOUNT, (UWORD)si->DispCount);
        m68k_write32(ctx, msi + M68K_SI_LONGINT, (ULONG)si->LongInt);
    }
}

static void window_gadgets_sync(struct M68KEmuContext *ctx, ULONG mw, const struct Window *w)
{
    ULONG link = mw + M68K_WIN_FIRSTGADGET;
    const struct Gadget *g;

    /* The window's own list, with its system gadgets, has no fixed length. */
    for (g = w->FirstGadget; g; g = g->NextGadget)
    {
        ULONG i = gadget_index(ctx, g);
        if (i < ctx->num_gadmap)
        {
            ULONG mg = ctx->gadmap[i].m68k;
            m68k_write32(ctx, link, mg);
            link = mg + M68K_GAD_NEXT;
            g = (const struct Gadget *)ctx->gadmap[i].native;
        }
    }
    m68k_write32(ctx, link, 0);
}

/* -438: AddGList(A0=window, A1=gadget, D0=position, D1=numGad, A2=requester) */
static IPTR thunk_intuition_AddGList_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    LONG n = (WORD)THUNK_D(1), pos = (WORD)THUNK_D(0), r;
    struct Gadget *g;
    if (!w) return (IPTR)-1;
    if (gt_gadget_native(ctx, THUNK_A(1)))
        gt_generic_in(ctx, THUNK_A(1));
    g = gadgets_from_m68k(ctx, THUNK_A(1), n);
    if (ctx->trace_calls)
        bug("[m68kemu] AddGList window %08lx (%p) first %08lx n %ld -> native %p\n",
            (unsigned long)THUNK_A(0), w, (unsigned long)THUNK_A(1), (long)n, g);
    if (!g) return (IPTR)-1;
    pos = gadget_units(ctx, w->FirstGadget, pos, TRUE);
    r = AddGList(w, g, pos, gadget_units(ctx, g, n, TRUE), NULL);
    window_gadgets_sync(ctx, THUNK_A(0), w);
    return (IPTR)gadget_units(ctx, w->FirstGadget, r, FALSE);
}

/* -42: AddGadget(A0=window, A1=gadget, D0=position) */
static IPTR thunk_intuition_AddGadget_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    struct Gadget *g = w ? gadgets_from_m68k(ctx, THUNK_A(1), 1) : NULL;
    LONG n, pos, r;
    if (!g) return (IPTR)-1;
    pos = gadget_units(ctx, w->FirstGadget, (WORD)THUNK_D(0), TRUE);
    n = gadget_units(ctx, g, 1, TRUE);
    r = n == 1 ? AddGadget(w, g, pos) : AddGList(w, g, pos, n, NULL);
    window_gadgets_sync(ctx, THUNK_A(0), w);
    return (IPTR)gadget_units(ctx, w->FirstGadget, r, FALSE);
}

/* -432: RefreshGList(A0=gadgets, A1=window, A2=requester, D0=numGad) */
static IPTR thunk_intuition_RefreshGList_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    struct Requester *r = requester_of_call(ctx, THUNK_A(2));
    LONG n = (WORD)THUNK_D(0);
    /* -2 on a requester gadget refreshes the requester's list: Intuition
       reads it from the requester, which needs a twin */
    if (!g || !w || (n == -2 && (g->GadgetType & GTYP_REQGADGET) && !r)) return 0;
    g = gadget_first(ctx, g);
    RefreshGList(g, w, r, gadget_units(ctx, g, n, TRUE));
    return 0;
}

/* -222: RefreshGadgets(A0=gadgets, A1=window, A2=requester) */
static IPTR thunk_intuition_RefreshGadgets_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    if (g && w) RefreshGList(gadget_first(ctx, g), w, requester_of_call(ctx, THUNK_A(2)), -1);
    return 0;
}

static IPTR remove_gadgets(struct M68KEmuContext *ctx, ULONG mw, ULONG mg, LONG n, BOOL single)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, mw);
    struct Gadget *g = gadget_native(ctx, mg), *prev = NULL;
    LONG count, r;
    if (!w || !g) return (IPTR)-1;
    g = gadget_first(ctx, g);
    count = gadget_units(ctx, g, n, TRUE);
    r = single && count == 1 ? RemoveGadget(w, g) : RemoveGList(w, g, count);
    if (r == (UWORD)-1) return (IPTR)r;

    /* Intuition leaves the last removed link intact. Keep the removed
       GadTools groups together for FreeGadgets, skipping classic copies
       as we release them and stopping before the remaining window list. */
    for (ULONG guard = 0; g && n && guard < M68KEMU_MAX_GADGETS; guard++)
    {
        ULONG i = gadget_index(ctx, g);
        struct Gadget *last = i < ctx->num_gadmap ? (struct Gadget *)ctx->gadmap[i].native : g;
        struct Gadget *next = last->NextGadget;
        if (i < ctx->num_gadmap && ctx->gadmap[i].gt)
        {
            if (prev) prev->NextGadget = g;
            prev = last;
            prev->NextGadget = NULL;
        }
        else
            gadget_unmap(ctx, last);
        g = next;
        if (n > 0) n--;
    }
    window_gadgets_sync(ctx, mw, w);
    return (IPTR)gadget_units(ctx, w->FirstGadget, r, FALSE);
}

/* -444: RemoveGList(A0=window, A1=gadget, D0=numGad) */
static IPTR thunk_intuition_RemoveGList_t(struct M68KEmuContext *ctx, void *cpu)
{
    return remove_gadgets(ctx, THUNK_A(0), THUNK_A(1), (WORD)THUNK_D(0), FALSE);
}

/* -228: RemoveGadget(A0=window, A1=gadget) */
static IPTR thunk_intuition_RemoveGadget_t(struct M68KEmuContext *ctx, void *cpu)
{
    return remove_gadgets(ctx, THUNK_A(0), THUNK_A(1), 1, TRUE);
}

/* -156: ModifyProp(A0=gadget, A1=window, A2=req, D0=flags, D1-D4=pots/bodies) */
static IPTR thunk_intuition_ModifyProp_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    if (!g) return 0;
    ModifyProp(g, w, requester_of_call(ctx, THUNK_A(2)), THUNK_D(0) | AUTOKNOB, THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4));
    gadgets_sync_back(ctx);
    return 0;
}

/* -468: NewModifyProp(A0=gadget, A1=window, A2=req, D0=flags, D1-D4, D5=numGad) */
static IPTR thunk_intuition_NewModifyProp_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    if (!g) return 0;
    NewModifyProp(g, w, requester_of_call(ctx, THUNK_A(2)), THUNK_D(0) | AUTOKNOB, THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4),
                  gadget_units(ctx, g, (WORD)THUNK_D(5), TRUE));
    gadgets_sync_back(ctx);
    return 0;
}

/* -186 OnGadget / -174 OffGadget (A0=gadget, A1=window, A2=req) */
static IPTR thunk_intuition_OnGadget_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    if (g) { OnGadget(g, w, requester_of_call(ctx, THUNK_A(2))); gadgets_sync_back(ctx); }
    return 0;
}
static IPTR thunk_intuition_OffGadget_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    if (g) { OffGadget(g, w, requester_of_call(ctx, THUNK_A(2))); gadgets_sync_back(ctx); }
    return 0;
}

#define GAD_SHADOW_BOBJ 31   /* SHADOW_BOBJ in m68kemu_boopsi.c: the shadow of a BOOPSI object */

/* the native object behind a BOOPSI gadget's stand-in; the type keeps any
   other shadow at the same address from being taken for a gadget */
static struct Gadget *gadget_boopsi_native(struct M68KEmuContext *ctx, ULONG mg)
{
    for (UWORD i = 0; mg && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mg && ctx->shadow_map[i].type == GAD_SHADOW_BOBJ)
            return (struct Gadget *)ctx->shadow_map[i].native_ptr;
    return NULL;
}

/* -462: ActivateGadget(A0=gadget, A1=window, A2=requester) */
static IPTR thunk_intuition_ActivateGadget_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gadget_native(ctx, THUNK_A(0));
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(1));
    struct Requester *r = requester_of_call(ctx, THUNK_A(2));
    BOOL result;
    if (g)
    {
        result = ActivateGadget(g, w, r);
        gadgets_sync_back(ctx);
        return (IPTR)result;
    }
    /* a BOOPSI gadget has no copy in the gadget map: its state lives in
       the native object, so there is nothing to copy back */
    if (!(g = gadget_boopsi_native(ctx, THUNK_A(0)))) return FALSE;
    return (IPTR)ActivateGadget(g, w, r);
}


/* ── Menus: a program's m68k Menu/MenuItem strip (big-endian, 32-bit
   pointers) is copied into native structures for SetMenuStrip. The map
   lets MENUPICK sync Flags (CHECKED) and NextSelect back into the
   program's own items; ItemAddress walks the program's strip directly. ── */
#define M68K_MENU_NEXT     0
#define M68K_MENU_LEFT     4
#define M68K_MENU_TOP      6
#define M68K_MENU_WIDTH    8
#define M68K_MENU_HEIGHT   10
#define M68K_MENU_FLAGS    12
#define M68K_MENU_NAME     14
#define M68K_MENU_FIRST    18
#define M68K_MI_NEXT       0
#define M68K_MI_LEFT       4
#define M68K_MI_TOP        6
#define M68K_MI_WIDTH      8
#define M68K_MI_HEIGHT     10
#define M68K_MI_FLAGS      12
#define M68K_MI_MUTEX      14
#define M68K_MI_ITEMFILL   18
#define M68K_MI_SELECTFILL 22
#define M68K_MI_COMMAND    26
#define M68K_MI_SUBITEM    28
#define M68K_MI_NEXTSELECT 32

static void menumap_add(struct M68KEmuContext *ctx, ULONG m, APTR n, UBYTE is_menu)
{
    if (ctx->num_menumap < M68KEMU_MAX_MENUITEMS)
    {
        ctx->menumap[ctx->num_menumap].m68k = m;
        ctx->menumap[ctx->num_menumap].native = n;
        ctx->menumap[ctx->num_menumap].is_menu = is_menu;
        ctx->menumap[ctx->num_menumap].owner = 0;
        ctx->menumap[ctx->num_menumap].font = NULL;
        ctx->num_menumap++;
    }
}

static APTR menu_fill_from_m68k(struct M68KEmuContext *ctx, ULONG mf, BOOL text)
{
    if (!mf) return NULL;
    if (text)
    {
        struct IntuiText *it = AllocMem(sizeof(struct IntuiText), MEMF_CLEAR);
        if (it) translate_intuitext(ctx, mf, it, 8);
        return it;
    }
    return image_from_m68k(ctx, mf, 16);
}

static void menu_fill_free(APTR f, BOOL text)
{
    if (!f) return;
    if (text) { free_intuitext_chain((struct IntuiText *)f); FreeMem(f, sizeof(struct IntuiText)); }
    else image_free((struct Image *)f);
}

static BOOL strip_contains(struct Menu *m, APTR node)
{
    for (; m; m = m->NextMenu)
    {
        if (m == node) return TRUE;
        for (struct MenuItem *it = m->FirstItem; it; it = it->NextItem)
        {
            if (it == node) return TRUE;
            for (struct MenuItem *sub = it->SubItem; sub; sub = sub->NextItem)
                if (sub == node) return TRUE;
        }
    }
    return FALSE;
}

struct MenuLink
{
    APTR node, next, child;
    UBYTE menu;
};

static struct M68KMenuEntry *gt_find(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!addr) return NULL;
    for (ULONG i = 0; i < ctx->num_menumap; i++)
        if (ctx->menumap[i].owner && ctx->menumap[i].m68k == addr)
            return &ctx->menumap[i];
    return NULL;
}

static BOOL gt_attached(struct M68KEmuContext *ctx, APTR node)
{
    for (int i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
        if (strip_contains(ctx->menustrips[i].strip, node)) return TRUE;
    return FALSE;
}

/* Stage only this root's links. A repeated or untyped target ends the branch.
   An attached node cancels the entire update, including the detached prefix. */
static BOOL gt_collect(struct M68KEmuContext *ctx, struct MenuLink *links, ULONG addr,
                       int depth, APTR *out)
{
    while (addr)
    {
        struct M68KMenuEntry *e = gt_find(ctx, addr);
        if (!e || e->images || e->is_menu != (depth == 0)) break;
        struct MenuLink *link = &links[e - ctx->menumap];
        if (link->node) break;
        if (gt_attached(ctx, e->native)) return FALSE;
        *out = link->node = e->native;
        link->menu = e->is_menu;
        ULONG offset = (depth == 0) ? M68K_MENU_FIRST : M68K_MI_SUBITEM;
        if (depth < 2 && !gt_collect(ctx, links, m68k_read32(ctx, addr + offset),
                                     depth + 1, &link->child)) return FALSE;
        out = &link->next;
        addr = m68k_read32(ctx, addr + ((depth == 0) ? M68K_MENU_NEXT : M68K_MI_NEXT));
    }
    return TRUE;
}

/* Keep the old edges for a failed native Set, even if detaching a manual
   strip compacts the map. */
static void gt_swap_links(struct MenuLink *links, ULONG count)
{
    for (ULONG i = 0; i < count; i++)
    {
        struct MenuLink *link = &links[i];
        if (!link->node) continue;
        struct MenuLink old = *link;
        if (link->menu)
        {
            struct Menu *m = link->node;
            *link = (struct MenuLink){ m, m->NextMenu, m->FirstItem, 1 };
            m->NextMenu = old.next;
            m->FirstItem = old.child;
        }
        else
        {
            struct MenuItem *it = link->node;
            *link = (struct MenuLink){ it, it->NextItem, it->SubItem, 0 };
            it->NextItem = old.next;
            it->SubItem = old.child;
        }
    }
}

static BOOL gt_prepare_links(struct M68KEmuContext *ctx, struct M68KMenuEntry *root,
                             struct MenuLink **links)
{
    APTR head = NULL;
    if (root->images) return !root->is_menu || root->owner == root->m68k;
    if (gt_attached(ctx, root->native)) return TRUE;
    *links = AllocVec(ctx->num_menumap * sizeof(**links), MEMF_CLEAR);
    if (!*links) return FALSE;
    if (gt_collect(ctx, *links, root->m68k, (root->is_menu) ? 0 : 1, &head))
        gt_swap_links(*links, ctx->num_menumap);
    else
    {
        FreeVec(*links);
        *links = NULL;
    }
    return TRUE;
}

static struct MenuItem *items_from_m68k(struct M68KEmuContext *ctx, ULONG mi, int depth)
{
    struct MenuItem *first = NULL, *prev = NULL;
    int guard = 0;
    while (mi && guard++ < 128)
    {
        struct MenuItem *n = AllocMem(sizeof(struct MenuItem), MEMF_CLEAR);
        BOOL text;
        if (!n) break;
        n->LeftEdge = (WORD)m68k_read16(ctx, mi + M68K_MI_LEFT);
        n->TopEdge  = (WORD)m68k_read16(ctx, mi + M68K_MI_TOP);
        n->Width    = (WORD)m68k_read16(ctx, mi + M68K_MI_WIDTH);
        n->Height   = (WORD)m68k_read16(ctx, mi + M68K_MI_HEIGHT);
        n->Flags    = m68k_read16(ctx, mi + M68K_MI_FLAGS);
        n->MutualExclude = m68k_read32(ctx, mi + M68K_MI_MUTEX);
        text = (n->Flags & ITEMTEXT) != 0;
        n->ItemFill   = menu_fill_from_m68k(ctx, m68k_read32(ctx, mi + M68K_MI_ITEMFILL), text);
        n->SelectFill = menu_fill_from_m68k(ctx, m68k_read32(ctx, mi + M68K_MI_SELECTFILL), text);
        n->Command  = ctx->mem[mi + M68K_MI_COMMAND];
        n->NextSelect = MENUNULL;
        if (depth == 0)
            n->SubItem = items_from_m68k(ctx, m68k_read32(ctx, mi + M68K_MI_SUBITEM), 1);
        menumap_add(ctx, mi, n, 0);
        if (prev) prev->NextItem = n; else first = n;
        prev = n;
        mi = m68k_read32(ctx, mi + M68K_MI_NEXT);
    }
    return first;
}

static struct Menu *menus_from_m68k(struct M68KEmuContext *ctx, ULONG mm)
{
    struct Menu *first = NULL, *prev = NULL;
    int guard = 0;
    while (mm && guard++ < 32)
    {
        struct Menu *n = AllocMem(sizeof(struct Menu), MEMF_CLEAR);
        ULONG name;
        if (!n) break;
        n->LeftEdge = (WORD)m68k_read16(ctx, mm + M68K_MENU_LEFT);
        n->TopEdge  = (WORD)m68k_read16(ctx, mm + M68K_MENU_TOP);
        n->Width    = (WORD)m68k_read16(ctx, mm + M68K_MENU_WIDTH);
        n->Height   = (WORD)m68k_read16(ctx, mm + M68K_MENU_HEIGHT);
        n->Flags    = m68k_read16(ctx, mm + M68K_MENU_FLAGS);
        name = m68k_read32(ctx, mm + M68K_MENU_NAME);
        n->MenuName = name ? (CONST_STRPTR)m68k_to_host(ctx, name) : NULL;
        n->FirstItem = items_from_m68k(ctx, m68k_read32(ctx, mm + M68K_MENU_FIRST), 0);
        menumap_add(ctx, mm, n, 1);
        if (prev) prev->NextMenu = n; else first = n;
        prev = n;
        mm = m68k_read32(ctx, mm + M68K_MENU_NEXT);
    }
    return first;
}

static void items_free(struct MenuItem *it)
{
    while (it)
    {
        struct MenuItem *nx = it->NextItem;
        BOOL text = (it->Flags & ITEMTEXT) != 0;
        items_free(it->SubItem);
        menu_fill_free(it->ItemFill, text);
        menu_fill_free(it->SelectFill, text);
        FreeMem(it, sizeof(struct MenuItem));
        it = nx;
    }
}

static void menus_free(struct M68KEmuContext *ctx, struct Menu *m)
{
    ULONG i, j;
    /* drop the map entries that point into this strip */
    for (i = 0, j = 0; i < ctx->num_menumap; i++)
    {
        BOOL mine = FALSE;
        struct Menu *mm;
        for (mm = m; mm && !mine; mm = mm->NextMenu)
        {
            struct MenuItem *it, *sub;
            if ((APTR)mm == ctx->menumap[i].native) mine = TRUE;
            for (it = mm->FirstItem; it && !mine; it = it->NextItem)
            {
                if ((APTR)it == ctx->menumap[i].native) mine = TRUE;
                for (sub = it->SubItem; sub && !mine; sub = sub->NextItem)
                    if ((APTR)sub == ctx->menumap[i].native) mine = TRUE;
            }
        }
        if (!mine) ctx->menumap[j++] = ctx->menumap[i];
    }
    ctx->num_menumap = j;
    while (m)
    {
        struct Menu *nx = m->NextMenu;
        items_free(m->FirstItem);
        FreeMem(m, sizeof(struct Menu));
        m = nx;
    }
}

static ULONG menu_m68k_of(struct M68KEmuContext *ctx, APTR native)
{
    ULONG i;
    for (i = 0; i < ctx->num_menumap; i++)
        if (ctx->menumap[i].native == native) return ctx->menumap[i].m68k;
    return 0;
}

/* After MENUPICK or MENUVERIFY: copy Flags (CHECKED etc.) and NextSelect into the program's items */
static void menus_sync_back(struct M68KEmuContext *ctx)
{
    ULONG i;
    for (i = 0; i < ctx->num_menumap; i++)
    {
        if (ctx->menumap[i].is_menu)
        {
            struct Menu *n = (struct Menu *)ctx->menumap[i].native;
            m68k_write16(ctx, ctx->menumap[i].m68k + M68K_MENU_FLAGS, n->Flags);
        }
        else
        {
            struct MenuItem *n = (struct MenuItem *)ctx->menumap[i].native;
            m68k_write16(ctx, ctx->menumap[i].m68k + M68K_MI_FLAGS, n->Flags);
            m68k_write16(ctx, ctx->menumap[i].m68k + M68K_MI_NEXTSELECT, n->NextSelect);
        }
    }
}

/* Detach and forget the tracked menu strip on w; free its native copy only
   when menustrips[] recorded it as bridge-owned (menus_from_m68k). */
static BOOL strip_detach_window(struct M68KEmuContext *ctx, struct Window *w)
{
    int i;
    for (i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
        if (ctx->menustrips[i].window == w)
        {
            struct Menu *m = (struct Menu *)ctx->menustrips[i].strip;
            BOOL owned = ctx->menustrips[i].owned;
            ctx->menustrips[i].window = NULL;
            ctx->menustrips[i].strip = NULL;
            ctx->menustrips[i].owned = FALSE;
            ClearMenuStrip(w);
            if (m && owned)
                menus_free(ctx, m);
            return TRUE;
        }
    return FALSE;
}

/* Detach a GadTools-owned native strip from every window still pointing to it
   before FreeMenus() releases its memory. */
static void strip_detach_native(struct M68KEmuContext *ctx, APTR node)
{
    int i;
    for (i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
        if (ctx->menustrips[i].window && strip_contains(ctx->menustrips[i].strip, node))
        {
            struct Window *w = (struct Window *)ctx->menustrips[i].window;
            m68k_write32(ctx, ctx->menustrip_windows[i] + M68K_WIN_MENUSTRIP, 0);
            ctx->menustrips[i].window = NULL;
            ctx->menustrips[i].strip = NULL;
            ctx->menustrips[i].owned = FALSE;
            ClearMenuStrip(w);
        }
}

/* -264: SetMenuStrip(A0=window, A1=menu) / -702: ResetMenuStrip */
static IPTR thunk_intuition_SetMenuStrip_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    struct Menu *m;
    BOOL owned = FALSE;
    int i, slot = -1;
    if (!w || !THUNK_A(1)) return FALSE;
    struct M68KMenuEntry *root = gt_find(ctx, THUNK_A(1));
    struct MenuLink *links = NULL;
    ULONG count = ctx->num_menumap;
    for (i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
        if (!ctx->menustrips[i].window || ctx->menustrips[i].window == w) { slot = i; break; }
    if (slot < 0) return FALSE;
    if (root && (!root->is_menu || !gt_prepare_links(ctx, root, &links))) return FALSE;
    m = (root) ? root->native : NULL;
    strip_detach_window(ctx, w);
    m68k_write32(ctx, THUNK_A(0) + M68K_WIN_MENUSTRIP, 0);
    if (!m)
    {
        m = menus_from_m68k(ctx, THUNK_A(1));
        owned = TRUE;
    }
    if (!m) return FALSE;
    if (!SetMenuStrip(w, m))
    {
        if (links) gt_swap_links(links, count);
        FreeVec(links);
        if (owned) menus_free(ctx, m);
        return FALSE;
    }
    FreeVec(links);
    ctx->menustrips[slot].window = w;
    ctx->menustrips[slot].strip = m;
    ctx->menustrips[slot].owned = owned;
    ctx->menustrip_windows[slot] = THUNK_A(0);
    m68k_write32(ctx, THUNK_A(0) + M68K_WIN_MENUSTRIP, THUNK_A(1));
    return TRUE;
}

/* -54: ClearMenuStrip(A0=window) */
static IPTR thunk_intuition_ClearMenuStrip_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    if (!w) return 0;
    if (!strip_detach_window(ctx, w))
        ClearMenuStrip(w);
    m68k_write32(ctx, THUNK_A(0) + M68K_WIN_MENUSTRIP, 0);
    return 0;
}

/* -144: ItemAddress(A0=menustrip, D0=menunumber) on the program's own strip */
static IPTR thunk_intuition_ItemAddress_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mm = THUNK_A(0), it;
    UWORD num = (UWORD)THUNK_D(0);
    UWORD mnum = MENUNUM(num), inum = ITEMNUM(num), snum = SUBNUM(num);
    if (num == MENUNULL || !mm) return 0;
    while (mm && mnum--) mm = m68k_read32(ctx, mm + M68K_MENU_NEXT);
    if (!mm || inum == NOITEM) return 0;
    it = m68k_read32(ctx, mm + M68K_MENU_FIRST);
    while (it && inum--) it = m68k_read32(ctx, it + M68K_MI_NEXT);
    if (!it || snum == NOSUB) return it;
    it = m68k_read32(ctx, it + M68K_MI_SUBITEM);
    while (it && snum--) it = m68k_read32(ctx, it + M68K_MI_NEXT);
    return it;
}

/* -192 OnMenu / -180 OffMenu (A0=window, D0=menunumber) */
static IPTR thunk_intuition_OnMenu_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    if (w) { OnMenu(w, (UWORD)THUNK_D(0)); menus_sync_back(ctx); }
    return 0;
}
static IPTR thunk_intuition_OffMenu_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    if (w) { OffMenu(w, (UWORD)THUNK_D(0)); menus_sync_back(ctx); }
    return 0;
}

/* intuition -396: AllocRemember(A0=key, D0=size, D1=flags).
   A 68k Remember holds the next pointer, size and block pointer. */
static IPTR thunk_intuition_AllocRemember(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG key = THUNK_A(0), size = THUNK_D(0);
    ULONG node, block;

    if (!m68k_in_mem(ctx, key, 4) || !m68k_write_allowed(ctx, key))
        return 0;
    node = M68KEmu_HeapAlloc(ctx, 12, MEMF_ANY);
    if (!node)
        return 0;
    block = M68KEmu_HeapAlloc(ctx, size, THUNK_D(1));
    if (!block)
    {
        M68KEmu_HeapFree(ctx, node, 12);
        return 0;
    }

    m68k_write32(ctx, node, m68k_read32(ctx, key));
    m68k_write32(ctx, node + 4, size);
    m68k_write32(ctx, node + 8, block);
    m68k_write32(ctx, key, node);
    return block;
}

/* intuition -408: FreeRemember(A0=key, D0=reallyForget).
   reallyForget is a BOOL: only the low word of D0 counts. */
static IPTR thunk_intuition_FreeRemember(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG key = THUNK_A(0), node;
    BOOL really_forget = (UWORD)THUNK_D(0) != 0;

    if (!m68k_in_mem(ctx, key, 4) || !m68k_write_allowed(ctx, key))
        return 0;
    node = m68k_read32(ctx, key);
    while (m68k_in_mem(ctx, node, 12) && m68k_write_allowed(ctx, node))
    {
        ULONG next = m68k_read32(ctx, node);

        /* A chain that loops comes back to a node with no link and ends;
           the heap ignores a block that is already free. */
        m68k_write32(ctx, node, 0);
        if (really_forget)
            M68KEmu_HeapFree(ctx, m68k_read32(ctx, node + 8), m68k_read32(ctx, node + 4));
        M68KEmu_HeapFree(ctx, node, 12);
        node = next;
    }
    m68k_write32(ctx, key, 0);
    return 0;
}


/* ── GadTools menus: native GadTools builds the strip from the program's
   NewMenu array; the program gets an m68k mirror of it (with the UserData
   slot after each Menu/MenuItem, GTMENU(ITEM)_USERDATA), mapped item by
   item so SetMenuStrip attaches the native strip and MENUPICK syncs. ── */
#include <libraries/gadtools.h>
#include <proto/gadtools.h>

static APTR gt_native_of(struct M68KEmuContext *ctx, ULONG m68k)
{
    int i;
    for (i = 0; i < M68KEMU_MAX_GTMENUS; i++)
        if (ctx->gtmenus[i].m68k && ctx->gtmenus[i].m68k == m68k) return ctx->gtmenus[i].native;
    return NULL;
}

static void gt_sync_item(struct M68KEmuContext *ctx, struct MenuItem *it)
{
    ULONG mi = menu_m68k_of(ctx, it);
    if (!mi) return;
    m68k_write16(ctx, mi + M68K_MI_LEFT, it->LeftEdge);
    m68k_write16(ctx, mi + M68K_MI_TOP, it->TopEdge);
    m68k_write16(ctx, mi + M68K_MI_WIDTH, it->Width);
    m68k_write16(ctx, mi + M68K_MI_HEIGHT, it->Height);
    m68k_write16(ctx, mi + M68K_MI_FLAGS, it->Flags);
}

/* copy geometry and flags of the native strip into its m68k mirror */
static void gt_sync_mirror(struct M68KEmuContext *ctx, struct Menu *nm)
{
    for (; nm; nm = nm->NextMenu)
    {
        struct MenuItem *it, *sub;
        ULONG mm = menu_m68k_of(ctx, nm);
        if (mm)
        {
            m68k_write16(ctx, mm + M68K_MENU_LEFT, nm->LeftEdge);
            m68k_write16(ctx, mm + M68K_MENU_TOP, nm->TopEdge);
            m68k_write16(ctx, mm + M68K_MENU_WIDTH, nm->Width);
            m68k_write16(ctx, mm + M68K_MENU_HEIGHT, nm->Height);
            m68k_write16(ctx, mm + M68K_MENU_FLAGS, nm->Flags);
        }
        for (it = nm->FirstItem; it; it = it->NextItem)
        {
            gt_sync_item(ctx, it);
            for (sub = it->SubItem; sub; sub = sub->NextItem)
                gt_sync_item(ctx, sub);
        }
    }
}

static ULONG gt_mirror_items(struct M68KEmuContext *ctx, struct MenuItem *it, ULONG *ud, int *k)
{
    ULONG first = 0, prev = 0;
    for (; it; it = it->NextItem)
    {
        if (ctx->num_menumap == M68KEMU_MAX_MENUITEMS) return 0;
        ULONG mi = M68KEmu_HeapAlloc(ctx, 34 + 4, 0);
        if (!mi) return 0;
        memset(ctx->mem + mi, 0, 38);
        m68k_write16(ctx, mi + M68K_MI_FLAGS, it->Flags);
        m68k_write32(ctx, mi + M68K_MI_MUTEX, it->MutualExclude);
        ctx->mem[mi + M68K_MI_COMMAND] = it->Command;
        m68k_write16(ctx, mi + M68K_MI_NEXTSELECT, MENUNULL);
        m68k_write32(ctx, mi + 34, ud[(*k)++]);                 /* GTMENUITEM_USERDATA */
        menumap_add(ctx, mi, it, 0);
        if (it->SubItem)
        {
            ULONG sub = gt_mirror_items(ctx, it->SubItem, ud, k);
            if (!sub) return 0;
            m68k_write32(ctx, mi + M68K_MI_SUBITEM, sub);
        }
        if (prev) m68k_write32(ctx, prev + M68K_MI_NEXT, mi); else first = mi;
        prev = mi;
    }
    return first;
}

static ULONG gt_mirror_menus(struct M68KEmuContext *ctx, struct Menu *menus, ULONG nm,
                             int n, ULONG *ud);

static void gt_free_mirror(struct M68KEmuContext *ctx, ULONG i)
{
    M68KEmu_HeapFree(ctx, ctx->menumap[i].m68k, (ctx->menumap[i].is_menu) ? 34 : 38);
}

/* -48: CreateMenusA(A0=newmenu, A1=tags) */
static IPTR thunk_gadtools_CreateMenusA_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG nm = THUNK_A(0), p, *ud, first, start;
    int n = 0, i, k = 0, slot = -1;
    struct NewMenu *native;
    struct TagItem *tags;
    struct Menu *menus;
    BOOL titles = FALSE, images = FALSE;

    if (!nm) return 0;
    for (i = 0; i < M68KEMU_MAX_GTMENUS; i++)
        if (!ctx->gtmenus[i].m68k) { slot = i; break; }
    if (slot < 0) return 0;
    for (p = nm; ctx->mem[p] != NM_END && n < 1024; p += 20) n++;
    native = AllocVec((n + 1) * sizeof(struct NewMenu), MEMF_CLEAR);
    ud = AllocVec((n + 1) * sizeof(ULONG), MEMF_CLEAR);
    if (!native || !ud) { FreeVec(native); FreeVec(ud); return 0; }
    for (i = 0, p = nm; i < n; i++, p += 20)
    {
        ULONG lab = m68k_read32(ctx, p + 2), key = m68k_read32(ctx, p + 6);
        native[i].nm_Type = ctx->mem[p];
        if (native[i].nm_Type == NM_TITLE) titles = TRUE;
        if (native[i].nm_Type == IM_ITEM || native[i].nm_Type == IM_SUB) images = TRUE;
        native[i].nm_Label = lab == 0xFFFFFFFF ? NM_BARLABEL : (CONST_STRPTR)m68k_to_host(ctx, lab);
        native[i].nm_CommKey = key ? (CONST_STRPTR)m68k_to_host(ctx, key) : NULL;
        native[i].nm_Flags = m68k_read16(ctx, p + 10);
        native[i].nm_MutualExclude = m68k_read32(ctx, p + 12);
        native[i].nm_UserData = (APTR)(IPTR)m68k_read32(ctx, p + 16);
    }
    native[n].nm_Type = NM_END;
    tags = m68k_to_native_taglist(ctx, THUNK_A(1));
    menus = CreateMenusA(native, tags);
    if (tags) FreeVec(tags);
    if (!menus) { FreeVec(native); FreeVec(ud); return 0; }

    /* userdata in strip order: menus, their items, subitems (the NewMenu order) */
    for (i = 0; i < n; i++)
        if (native[i].nm_Type != NM_IGNORE) ud[k++] = (ULONG)(IPTR)native[i].nm_UserData;
    k = 0;
    /* Preserve the old menu-only mapping for unsupported image lists. */
    start = ctx->num_menumap;
    first = (titles || images) ? gt_mirror_menus(ctx, menus, nm, n, ud)
                               : gt_mirror_items(ctx, (struct MenuItem *)menus, ud, &k);
    FreeVec(native);
    FreeVec(ud);
    if (!first)
    {
        while (ctx->num_menumap > start)
            gt_free_mirror(ctx, --ctx->num_menumap);
        FreeMenus(menus);
        return 0;
    }
    for (ULONG j = start; j < ctx->num_menumap; j++)
    {
        ctx->menumap[j].owner = first;
        ctx->menumap[j].images = images;
    }
    ctx->gtmenus[slot].m68k = first;
    ctx->gtmenus[slot].native = menus;
    return first;
}

static ULONG gt_mirror_menus(struct M68KEmuContext *ctx, struct Menu *menus, ULONG nm,
                             int n, ULONG *ud)
{
    struct Menu *m;
    ULONG p, first = 0, prev = 0;
    int i, k = 0;
    for (m = menus; m; m = m->NextMenu)
    {
        if (ctx->num_menumap == M68KEMU_MAX_MENUITEMS) return 0;
        ULONG mm = M68KEmu_HeapAlloc(ctx, 30 + 4, 0), name;
        if (!mm) return 0;
        memset(ctx->mem + mm, 0, 34);
        m68k_write16(ctx, mm + M68K_MENU_FLAGS, m->Flags);
        name = 0;
        for (i = 0, p = nm; i < n; i++, p += 20)
            if (ctx->mem[p] == NM_TITLE && m68k_to_host(ctx, m68k_read32(ctx, p + 2)) == (APTR)m->MenuName)
                { name = m68k_read32(ctx, p + 2); break; }
        m68k_write32(ctx, mm + M68K_MENU_NAME, name);
        m68k_write32(ctx, mm + 30, ud[k++]);                     /* GTMENU_USERDATA */
        menumap_add(ctx, mm, m, 1);
        ULONG items = gt_mirror_items(ctx, m->FirstItem, ud, &k);
        if (m->FirstItem && !items) return 0;
        m68k_write32(ctx, mm + M68K_MENU_FIRST, items);
        if (prev) m68k_write32(ctx, prev + M68K_MENU_NEXT, mm); else first = mm;
        prev = mm;
    }
    return first;
}

static BOOL textattr_in(struct M68KEmuContext *ctx, ULONG m68k_ta, struct TextAttr *ta);
static APTR gfx_own(struct M68KEmuContext *ctx, ULONG size);

/* The context owns any layout fonts left over at exit. */
struct MenuFont
{
    struct TextAttr attr;
    ULONG refs;
};

static void gt_drop_font(struct M68KEmuContext *ctx, struct MenuFont *font)
{
    if (font && --font->refs == 0) m68k_gfx_disown(ctx, font);
}

/* Retain only the attributes installed by native layout, even on failure. */
static void gt_finish_layout(struct M68KEmuContext *ctx, struct Menu *m,
                             struct MenuFont *font, BOOL items)
{
    for (ULONG i = 0; i < ctx->num_menumap; i++)
    {
        struct M68KMenuEntry *e = &ctx->menumap[i];
        struct MenuItem *it = e->native;
        if (!e->owner || e->is_menu || !strip_contains(m, it)) continue;
        if (items) gt_sync_item(ctx, it);
        struct IntuiText *text = it->ItemFill;
        if (!(it->Flags & ITEMTEXT) || !text) continue;
        if (e->font && text->ITextFont == &e->font->attr) continue;
        gt_drop_font(ctx, e->font);
        e->font = (font && text->ITextFont == &font->attr) ? font : NULL;
        if (e->font) e->font->refs++;
    }
    gt_drop_font(ctx, font);
}

static ULONG gt_layout_value(struct M68KEmuContext *ctx, ULONG p, ULONG wanted)
{
    ULONG guard = 0;
    /* the generic copy handed out m68k memory: find the m68k pointer again */
    while (p && guard++ < 2048)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);
        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == wanted) return v;
        p += 8;
    }
    return 0;
}

static BOOL menu_layout_tags(struct M68KEmuContext *ctx, ULONG mtags, struct TagItem *tags,
                             struct MenuFont **font)
{
    struct TagItem *ti = FindTagItem(GTMN_TextAttr, tags);
    if (!ti) return TRUE;
    ULONG mta = gt_layout_value(ctx, mtags, GTMN_TextAttr);
    ti->ti_Data = 0;  /* First match wins, even for NULL. */
    if (!mta) return TRUE;
    *font = m68k_gfx_own(ctx, sizeof(**font));
    if (!*font) return FALSE;
    (*font)->refs = 1;
    struct TextAttr *ta = &(*font)->attr;
    if (textattr_in(ctx, mta, ta))
        ti->ti_Data = (IPTR)ta;
    return TRUE;
}

static APTR gt_prepare_layout(struct M68KEmuContext *ctx, void *cpu, UBYTE menu,
                              struct TagItem **tags, struct MenuFont **font)
{
    struct M68KMenuEntry *root = gt_find(ctx, THUNK_A(0));
    struct MenuLink *links = NULL;
    ULONG mtags = THUNK_A(2);
    if (!root || root->is_menu != menu || !m68k_to_host_or_shadow(ctx, THUNK_A(1))) return NULL;
    *tags = m68k_to_native_taglist(ctx, mtags);
    if (mtags && !*tags) return NULL;
    if ((*tags && !menu_layout_tags(ctx, mtags, *tags, font)) ||
        !gt_prepare_links(ctx, root, &links))
    {
        gt_drop_font(ctx, *font);
        FreeVec(*tags);
        return NULL;
    }
    /* Item layout compares FirstItem and reads MenuName. Never walk the tag's strip. */
    struct TagItem *ti = (menu || !*tags) ? NULL : FindTagItem(GTMN_Menu, *tags);
    if (ti)
    {
        struct M68KMenuEntry *e = gt_find(ctx, gt_layout_value(ctx, mtags, GTMN_Menu));
        struct Menu *m = (e && e->is_menu && !e->images) ? e->native : NULL;
        ti->ti_Data = (IPTR)m;
        if (m && links && !gt_attached(ctx, m) &&
            m68k_read32(ctx, e->m68k + M68K_MENU_FIRST) == root->m68k)
            m->FirstItem = root->native;
    }
    FreeVec(links);
    return root->native;
}

/* -66: LayoutMenusA(A0=firstmenu, A1=vi, A2=tags) / -60: LayoutMenuItemsA(A0=firstitem, ...) */
static IPTR thunk_gadtools_LayoutMenusA_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct TagItem *tags;
    struct MenuFont *font = NULL;
    struct Menu *m = gt_prepare_layout(ctx, cpu, 1, &tags, &font);
    BOOL ok;
    if (!m) return FALSE;
    ok = LayoutMenusA(m, m68k_to_host_or_shadow(ctx, THUNK_A(1)), tags);
    if (tags) FreeVec(tags);
    gt_sync_mirror(ctx, m);
    gt_finish_layout(ctx, m, font, FALSE);
    return ok;
}

static IPTR thunk_gadtools_LayoutMenuItemsA_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct MenuItem *it = NULL;
    struct TagItem *tags;
    struct MenuFont *font = NULL;
    BOOL ok;
    it = gt_prepare_layout(ctx, cpu, 0, &tags, &font);
    if (!it) return FALSE;
    ok = LayoutMenuItemsA(it, m68k_to_host_or_shadow(ctx, THUNK_A(1)), tags);
    if (tags) FreeVec(tags);
    struct Menu m = { .FirstItem = it };
    gt_finish_layout(ctx, &m, font, TRUE);
    return ok;
}

/* Remove incoming native links before releasing a CreateMenusA allocation.
   The program owns its links and may already have edited them again. */
static void gt_unlink(struct M68KEmuContext *ctx, ULONG owner, APTR node)
{
    for (ULONG i = 0; i < ctx->num_menumap; i++)
    {
        struct M68KMenuEntry *e = &ctx->menumap[i];
        if (!e->owner || e->owner == owner || e->images) continue;
        if (e->is_menu)
        {
            struct Menu *m = e->native;
            if (m->NextMenu == node) m->NextMenu = NULL;
            if (m->FirstItem == node) m->FirstItem = NULL;
        }
        else
        {
            struct MenuItem *it = e->native;
            if (it->NextItem == node) it->NextItem = NULL;
            if (it->SubItem == node) it->SubItem = NULL;
        }
    }
}

/* -54: FreeMenus(A0=menu) */
static IPTR thunk_gadtools_FreeMenus_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mm = THUNK_A(0), i, j;
    struct Menu *m = (struct Menu *)gt_native_of(ctx, mm);
    if (!m) return 0;
    for (i = 0; i < ctx->num_menumap; i++)
        if (ctx->menumap[i].owner == mm)
        {
            strip_detach_native(ctx, ctx->menumap[i].native);
            gt_unlink(ctx, mm, ctx->menumap[i].native);
        }
    for (i = 0; i < M68KEMU_MAX_GTMENUS; i++)
        if (ctx->gtmenus[i].m68k == mm) { ctx->gtmenus[i].m68k = 0; ctx->gtmenus[i].native = NULL; }
    /* the mirror goes with it: free the m68k blocks this strip mapped */
    for (i = 0, j = 0; i < ctx->num_menumap; i++)
    {
        if (ctx->menumap[i].owner == mm)
        {
            gt_drop_font(ctx, ctx->menumap[i].font);
            gt_free_mirror(ctx, i);
        }
        else
            ctx->menumap[j++] = ctx->menumap[i];
    }
    ctx->num_menumap = j;
    FreeMenus(m);
    return 0;
}

/* -72: GT_GetIMsg(A0=port) / -78: GT_ReplyIMsg(A1=imsg): GadTools filters
   its own gadget traffic, then the message reaches the program like GetMsg */
static IPTR thunk_gadtools_GT_GetIMsg_t(struct M68KEmuContext *ctx, void *cpu)
{
    struct MsgPort *port = (struct MsgPort *)shadow_lookup(ctx, THUNK_A(0));
    struct IntuiMessage *imsg;
    if (!port) return 0;
    idcmp_retire(ctx, port, TRUE);
    imsg = GT_GetIMsg(port);
    ULONG mi = imsg ? imsg_to_m68k(ctx, imsg) : 0;
    if (imsg && !mi) GT_ReplyIMsg(imsg);
    return mi;
}

static IPTR thunk_gadtools_GT_ReplyIMsg_t(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(1);
    struct IntuiMessage *imsg = (struct IntuiMessage *)shadow_lookup(ctx, m);
    if (imsg)
    {
        if (imsg->Class == IDCMP_MENUVERIFY)
            imsg->Code = m68k_read16(ctx, m + 24);
        /* A still-linked head never passed through the GadTools filter.
           Only a filtered message has the extension GT_ReplyIMsg reads. */
        BOOL linked = FALSE;
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].m68k_addr == m)
            {
                linked = idcmp_linked(ctx, i, TRUE);
                break;
            }
        idcmp_collected(ctx, m);
        if (linked)
            ReplyMsg(&imsg->ExecMessage);
        else
            GT_ReplyIMsg(imsg);
        shadow_destroy(ctx, shadow_find_layout("IntuiMessage"), m);
    }
    return 0;
}

/* ── GadTools gadgets: GadTools builds them natively; the program walks an
   m68k mirror of each (GadgetID, box, flags, NextGadget) kept in gadmap ── */
#define M68K_SIZEOF_GADGET 44
/* AROS builds GadTools gadgets as BOOPSI objects; the 44-byte mirror is no
   ExtGadget and has no StringInfo extension. Blitz also reads STRINGEXTEND/
   TABCYCLE as "free GadgetRender/SelectRender" and loses its stack on NULL. */
#define GT_MIRROR_FLAGS(f) ((UWORD)((f) & ~(GFLG_EXTENDED | GFLG_STRINGEXTEND | GFLG_TABCYCLE)))

static ULONG gt_strinfo_stride(ULONG maxc)
{
    return (maxc + 1) & ~1UL;
}

/* Copy a GadTools STRING_KIND or INTEGER_KIND gadget's native StringInfo
   into its 68k mirror block (36-byte StringInfo + Buffer + UndoBuffer). */
static void gt_strinfo_sync_one(struct M68KEmuContext *ctx, ULONG i)
{
    struct Gadget *g = (struct Gadget *)ctx->gadmap[i].native;
    struct StringInfo *si;
    ULONG msi = ctx->gadmap[i].msi;
    ULONG maxc = ctx->gadmap[i].msi_maxc;
    ULONG stride = gt_strinfo_stride(maxc);
    ULONG mbuf, mundo;
    STRPTR buffer, undo;

    if (!msi || !maxc || !g || !g->SpecialInfo)
        return;
    if (!m68k_in_mem(ctx, msi, M68K_SIZEOF_STRINGINFO + stride * 2))
        return;
    si = (struct StringInfo *)g->SpecialInfo;
    buffer = si->Buffer;
    undo = si->UndoBuffer;
    if (buffer != ctx->gadmap[i].msi_buffer || undo != ctx->gadmap[i].msi_undo)
        return;
    mbuf = msi + M68K_SIZEOF_STRINGINFO;
    mundo = mbuf + stride;

    m68k_write32(ctx, msi + M68K_SI_BUFFER,     mbuf);
    m68k_write32(ctx, msi + M68K_SI_UNDOBUFFER, mundo);
    m68k_write16(ctx, msi + M68K_SI_BUFFERPOS,  (UWORD)si->BufferPos);
    /* Report MaxChars as it was at creation. */
    m68k_write16(ctx, msi + M68K_SI_MAXCHARS,   (UWORD)maxc);
    m68k_write16(ctx, msi + M68K_SI_DISPPOS,    (UWORD)si->DispPos);
    m68k_write16(ctx, msi + M68K_SI_UNDOPOS,    (UWORD)si->UndoPos);
    m68k_write16(ctx, msi + M68K_SI_NUMCHARS,   (UWORD)si->NumChars);
    m68k_write16(ctx, msi + M68K_SI_DISPCOUNT,  (UWORD)si->DispCount);
    m68k_write16(ctx, msi + M68K_SI_CLEFT,      (UWORD)si->CLeft);
    m68k_write16(ctx, msi + M68K_SI_CTOP,       (UWORD)si->CTop);
    m68k_write32(ctx, msi + M68K_SI_LONGINT,    (ULONG)si->LongInt);

    if (buffer)
    {
        size_t len = strnlen((const char *)buffer, maxc - 1);
        memcpy(ctx->mem + mbuf, buffer, len);
        ctx->mem[mbuf + len] = '\0';
    }
    else
        ctx->mem[mbuf] = '\0';

    if (undo)
    {
        size_t len = strnlen((const char *)undo, maxc - 1);
        memcpy(ctx->mem + mundo, undo, len);
        ctx->mem[mundo + len] = '\0';
    }
    else
        ctx->mem[mundo] = '\0';
}

static void gt_strinfo_sync_gadget(struct M68KEmuContext *ctx, ULONG mg)
{
    for (ULONG i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].m68k == mg && ctx->gadmap[i].gt && ctx->gadmap[i].msi)
        {
            gt_strinfo_sync_one(ctx, i);
            return;
        }
}

static ULONG gt_strinfo_buf(struct M68KEmuContext *ctx, ULONG mg)
{
    for (ULONG i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].m68k == mg && ctx->gadmap[i].gt && ctx->gadmap[i].msi)
            return ctx->gadmap[i].msi + M68K_SIZEOF_STRINGINFO;
    return 0;
}

/* A slider display function may already have seen mg during construction. */
static ULONG gt_mirror(struct M68KEmuContext *ctx, struct Gadget *g, ULONG mprev, ULONG kind, ULONG mg)
{
    ULONG idx;
    if (ctx->num_gadmap >= M68KEMU_MAX_GADGETS)
        return 0;
    if (!mg && !(mg = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_GADGET, 0)))
        return 0;
    memset(ctx->mem + mg, 0, M68K_SIZEOF_GADGET);
    m68k_write16(ctx, mg + M68K_GAD_LEFT,   (UWORD)g->LeftEdge);
    m68k_write16(ctx, mg + M68K_GAD_TOP,    (UWORD)g->TopEdge);
    m68k_write16(ctx, mg + M68K_GAD_WIDTH,  (UWORD)g->Width);
    m68k_write16(ctx, mg + M68K_GAD_HEIGHT, (UWORD)g->Height);
    m68k_write16(ctx, mg + M68K_GAD_FLAGS,  GT_MIRROR_FLAGS(g->Flags));
    m68k_write16(ctx, mg + M68K_GAD_ACTIV,  g->Activation);
    m68k_write16(ctx, mg + M68K_GAD_TYPE,   g->GadgetType);
    m68k_write16(ctx, mg + M68K_GAD_ID,     g->GadgetID);
    m68k_write32(ctx, mg + M68K_GAD_USERDATA, (ULONG)(IPTR)g->UserData);
    idx = ctx->num_gadmap++;
    ctx->gadmap[idx].m68k = mg;
    ctx->gadmap[idx].native = g;
    ctx->gadmap[idx].gt = (UWORD)kind + 1;
    ctx->gadmap[idx].first = NULL;
    ctx->gadmap[idx].children = 0;
    /* CreateGadgetA has just replaced previous->NextGadget and returned
       the last object. Save the prefix now, while previous is still known. */
    if (mprev)
    {
        const struct Gadget *prev = gadget_native(ctx, mprev);
        struct Gadget *first = prev ? prev->NextGadget : NULL;
        struct Gadget *item = first;
        UWORD children = 0;

        while (item && item != g && children < M68KEMU_MAX_GADGETS && !gadget_m68k(ctx, item))
        {
            children++;
            item = item->NextGadget;
        }
        if (item == g && children)
        {
            ctx->gadmap[idx].first = first;
            ctx->gadmap[idx].children = children;
        }
    }
    ctx->gadmap[idx].msi = 0;
    ctx->gadmap[idx].msi_maxc = 0;
    if ((kind == STRING_KIND || kind == INTEGER_KIND) && g->SpecialInfo)
    {
        struct StringInfo *si = (struct StringInfo *)g->SpecialInfo;
        ULONG maxc = si->MaxChars > 0 ? (ULONG)si->MaxChars : 1;
        ULONG msi = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_STRINGINFO + gt_strinfo_stride(maxc) * 2,
                                    MEMF_CLEAR);
        if (msi)
        {
            ctx->gadmap[idx].msi = msi;
            ctx->gadmap[idx].msi_maxc = (UWORD)maxc;
            ctx->gadmap[idx].msi_buffer = si->Buffer;
            ctx->gadmap[idx].msi_undo = si->UndoBuffer;
            m68k_write32(ctx, mg + M68K_GAD_SPECIAL, msi);
            gt_strinfo_sync_one(ctx, idx);
        }
    }
    if (mprev) m68k_write32(ctx, mprev + M68K_GAD_NEXT, mg);
    return mg;
}

/* Keep numbers and listview addresses for gt_tags_in in their original
   32-bit form. Another library can use the same tag value for a pointer
   (GTMX_Active is ASLFR_InitialPattern), so only gt_tags_in uses this. */
static BOOL gt_numeric_tag(ULONG tag)
{
    switch (tag)
    {
        case GTIN_Number: case GTIN_MaxChars: case GTST_MaxChars:
        case GTNM_Number:
        case GTSL_Min: case GTSL_Max: case GTSL_Level: case GTSL_MaxPixelLen:
        case GTSL_DispFunc:
        case GTSC_Top: case GTSC_Total: case GTSC_Visible:
        case GTLV_Top: case GTLV_Selected: case GTLV_MakeVisible:
        case GTLV_Labels: case GTLV_ShowSelected: case GTLV_CallBack:
        case GTCY_Active: case GTMX_Active:
        case GTPA_Color: case GTPA_ColorOffset: case GTPA_NumColors:
            return TRUE;
        default:
            return FALSE;
    }
}

/* One gfx_owned block per attachment. The list comes first so the pointer
   retained by GadTools also identifies the allocation. */
struct GTLabels
{
    struct List list;
    struct GTLabels *next;
    struct Gadget *gadget;
    ULONG address;
    struct Node nodes[];
};

/* Measure first, then repeat the same checks while filling the block.
   Nodes grow from the front, names from the end. ld_NumEntries is a WORD. */
/* On a refusal *stop is the list or node the walk could not accept. */
static ULONG gt_labels_walk(struct M68KEmuContext *ctx, ULONG ml, struct GTLabels *copy,
                            ULONG capacity, ULONG *stop)
{
    ULONG used = sizeof(*copy), count = 0;
    char *end = (copy) ? (char *)copy + capacity : NULL;

    *stop = ml;
    if ((ml & 1) || !m68k_in_mem(ctx, ml, 12) || m68k_read32(ctx, ml + 4))
        return 0;
    /* GadTools follows ln_Succ. ADDTAIL rebuilds even stale backward links. */
    for (ULONG p = m68k_read32(ctx, ml); p != ml + 4; p = m68k_read32(ctx, p))
    {
        *stop = p;
        if (count == 32767 || (p & 1) || !m68k_in_mem(ctx, p, M68K_SIZEOF_NODE))
            return 0;
        /* A node without a name shows as an empty line */
        ULONG name = m68k_read32(ctx, p + 10), len = 0;
        if ((name && !m68k_in_mem(ctx, name, 1)) || capacity - used <= sizeof(struct Node))
            return 0;
        if (name)
        {
            ULONG limit = capacity - used - sizeof(struct Node);
            if (limit > ctx->mem_size - name)
                limit = ctx->mem_size - name;
            len = strnlen((const char *)ctx->mem + name, limit);
            if (len == limit)
                return 0;
        }
        used += sizeof(struct Node) + len + 1;
        if (copy)
        {
            end -= len + 1;
            memcpy(end, ctx->mem + name, len);
            end[len] = 0;
            copy->nodes[count].ln_Name = end;
            ADDTAIL(&copy->list, &copy->nodes[count]);
        }
        count++;
    }
    return used;
}

static IPTR gt_labels_in(struct M68KEmuContext *ctx, ULONG ml)
{
    if (!ml) return 0;
    if (ml == 0xffffffffUL) return (IPTR)-1;

    ULONG stop, size = gt_labels_walk(ctx, ml, NULL, 4 * 1024 * 1024, &stop);
    struct GTLabels *copy = (size) ? gfx_own(ctx, size) : NULL;
    if (copy)
    {
        NEWLIST(&copy->list);
        copy->address = ml;
        if (gt_labels_walk(ctx, ml, copy, size, &stop) == size)
            return (IPTR)&copy->list;
        m68k_gfx_disown(ctx, copy);
    }
    m68k_log(ctx, "GTLV_Labels: cannot copy list at %08lx, stopped at %08lx: using NULL",
             (unsigned long)ml, (unsigned long)stop);
    return 0;
}

static struct GTLabels **gt_labels_slot(struct M68KEmuContext *ctx, struct Gadget *g)
{
    struct GTLabels **slot = &ctx->gt_labels;
    while (*slot && (*slot)->gadget != g)
        slot = &(*slot)->next;
    return slot;
}

static void gt_labels_drop(struct M68KEmuContext *ctx, struct Gadget *g)
{
    struct GTLabels **slot = gt_labels_slot(ctx, g);
    struct GTLabels *old = *slot;
    if (old)
    {
        *slot = old->next;
        m68k_gfx_disown(ctx, old);
    }
}

/* The old list must survive the native call, including any redraw. */
static void gt_tags_done(struct M68KEmuContext *ctx, struct Gadget *g, struct TagItem *tags)
{
    struct TagItem *ti, *state = tags;
    if (!tags) return;
    while ((ti = NextTagItem(&state)))
    {
        if (ti->ti_Tag != GTLV_Labels) continue;
        gt_labels_drop(ctx, g);
        if (!ti->ti_Data || ti->ti_Data == (IPTR)-1) continue;
        struct GTLabels *copy = (struct GTLabels *)ti->ti_Data;
        if (!g)
        {
            m68k_gfx_disown(ctx, copy);
            continue;
        }
        copy->gadget = g;
        copy->next = ctx->gt_labels;
        ctx->gt_labels = copy;
    }
    FreeVec(tags);
}

static IPTR gt_show_selected(struct M68KEmuContext *ctx, ULONG mg)
{
    if (mg == 0xffffffffUL) return (IPTR)-1;
    for (ULONG i = 0; i < ctx->num_gadmap; i++)
        if (ctx->gadmap[i].m68k == mg && ctx->gadmap[i].gt == STRING_KIND + 1)
            return (IPTR)ctx->gadmap[i].native;
    return 0;
}

/* The display function gets the slider but no user data. During OM_NEW
   only the creating task knows which call is in progress. */
struct GTDisplay
{
    struct GTDisplay *next;
    struct M68KEmuContext *ctx;
    struct Task *creator;
    const struct Gadget *gadget;
    ULONG entry, mirror;
};

static struct GTDisplay *gt_displays;
static ULONG gt_display_guard;

static void gt_disp_lock(void)
{
    Forbid();
    while (__atomic_exchange_n(&gt_display_guard, 1, __ATOMIC_ACQUIRE))
        ;
}

static void gt_disp_unlock(void)
{
    __atomic_store_n(&gt_display_guard, 0, __ATOMIC_RELEASE);
    Permit();
}

static IPTR gt_display(struct Gadget *g, WORD level)
{
    struct Task *me = FindTask(NULL);
    struct GTDisplay *d, *pending = NULL;
    struct M68KEmuContext *ctx;
    struct M68KInputOwner owner;
    ULONG result;
    BOOL held;
    LONG value = level;

    /* Pin the record with the program lock before dropping the list guard.
       Never wait for a task that may itself be waiting on input.device. */
    gt_disp_lock();
    for (d = gt_displays; d; d = d->next)
    {
        if (d->gadget == g && g) break;
        if (!pending && d->creator == me) pending = d;
    }
    if (!d) d = pending;
    if (!d)
    {
        gt_disp_unlock();
        return (IPTR)value;
    }
    ctx = d->ctx;
    held = __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == me;
    if (!held && !m68k_gil_try_hold(ctx, &owner))
    {
        gt_disp_unlock();
        return (IPTR)value;
    }
    gt_disp_unlock();

    if (ctx->running && !ctx->faulted && (!held || m68k_ts_find(ctx, me)) &&
        M68KEmu_CallSlider(ctx, d->entry, d->mirror, level, &result) && !ctx->faulted)
        value = (LONG)result;
    if (!held) m68k_gil_unhold(ctx);
    return (IPTR)value;
}

static struct GTDisplay *gt_disp_begin(struct M68KEmuContext *ctx, const struct NewGadget *ng,
                                      ULONG entry, struct TagItem *ti)
{
    struct GTDisplay *d;
    ULONG mg;

    if ((entry & 1) || !m68k_in_mem(ctx, entry, 4) ||
        ctx->num_gadmap >= M68KEMU_MAX_GADGETS || !M68KEmu_PrepareInputCallback(ctx))
        return NULL;
    d = AllocVec(sizeof(*d), MEMF_CLEAR);
    if (!d) return NULL;
    mg = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_GADGET, MEMF_CLEAR);
    if (!mg)
    {
        FreeVec(d);
        return NULL;
    }
    /* The level text can call the program before CreateGadgetA returns. */
    m68k_write16(ctx, mg + M68K_GAD_LEFT,   (UWORD)ng->ng_LeftEdge);
    m68k_write16(ctx, mg + M68K_GAD_TOP,    (UWORD)ng->ng_TopEdge);
    m68k_write16(ctx, mg + M68K_GAD_WIDTH,  (UWORD)ng->ng_Width);
    m68k_write16(ctx, mg + M68K_GAD_HEIGHT, (UWORD)ng->ng_Height);
    m68k_write16(ctx, mg + M68K_GAD_ID,     ng->ng_GadgetID);
    m68k_write32(ctx, mg + M68K_GAD_USERDATA, (ULONG)(IPTR)ng->ng_UserData);
    d->ctx = ctx;
    d->creator = FindTask(NULL);
    d->entry = entry;
    d->mirror = mg;
    gt_disp_lock();
    d->next = gt_displays;
    gt_displays = d;
    gt_disp_unlock();
    ti->ti_Tag = GTSL_DispFunc;
    ti->ti_Data = (IPTR)gt_display;
    return d;
}

/* The caller holds the program lock. Unlink under the guard, free outside it. */
static void gt_disp_drop(struct M68KEmuContext *ctx, const struct Gadget *g)
{
    struct GTDisplay **slot, *d, *removed = NULL;

    gt_disp_lock();
    slot = &gt_displays;
    while ((d = *slot))
    {
        if (d->ctx == ctx && (!g || d->gadget == g))
        {
            *slot = d->next;
            d->next = removed;
            removed = d;
        }
        else
            slot = &d->next;
    }
    gt_disp_unlock();
    while ((d = removed))
    {
        removed = d->next;
        FreeVec(d);
    }
}

/* On success the gadget map owns the mirror. Otherwise undo the reservation. */
static void gt_disp_finish(struct GTDisplay *d, const struct Gadget *g)
{
    gt_disp_lock();
    d->creator = NULL;
    d->gadget = g;
    if (!g)
    {
        struct GTDisplay **slot = &gt_displays;
        while (*slot != d) slot = &(*slot)->next;
        *slot = d->next;
    }
    gt_disp_unlock();
    if (!g)
    {
        M68KEmu_HeapFree(d->ctx, d->mirror, M68K_SIZEOF_GADGET);
        FreeVec(d);
    }
}

void m68k_gt_disp_cleanup(struct M68KEmuContext *ctx)
{
    m68k_gil_hold(ctx);
    gt_disp_drop(ctx, NULL);
    m68k_gil_unhold(ctx);
}

/* RawDoFmt fetches a pointer for both C and BCPL strings. The level text
   supplies only a ULONG. Treat an unreadable format as unsafe too. */
static BOOL gt_level_needs_string(const struct M68KEmuContext *ctx, IPTR format)
{
    IPTR offset = format - (IPTR)ctx->mem;
    const char *p = (const char *)format;

    if (!format) return FALSE;
    if (offset >= ctx->mem_size || !memchr(p, 0, ctx->mem_size - offset))
        return TRUE;
    while (*p)
    {
        if (*p++ != '%') continue;
        if (*p == '%')
        {
            p++;
            continue;
        }
        if (*p == '-') p++;
        /* The width includes an optional zero padding flag. */
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '.')
        {
            p++;
            while (*p >= '0' && *p <= '9') p++;
        }
        if (*p == 'l' || *p == 'i') p++;
        if (*p == 's' || *p == 'b') return TRUE;
        if (*p) p++;
    }
    return FALSE;
}

/* GadTools tags: the generic copy, with the label string arrays rebuilt
   natively (they stay with the gadget, so gfx_own keeps them) */
static struct TagItem *gt_tags_in(struct M68KEmuContext *ctx, ULONG mtags,
                                  const struct NewGadget *ng, struct GTDisplay **display)
{
    struct TagItem *tags = m68k_to_native_taglist_typed(ctx, mtags, gt_numeric_tag);
    struct TagItem *ti, *tstate = tags, *disp = NULL, *format = NULL;
    ULONG entry = 0;

    while (tags && (ti = NextTagItem(&tstate)))
    {
        if (ti->ti_Tag == GTLV_Labels)
            ti->ti_Data = gt_labels_in(ctx, (ULONG)ti->ti_Data);
        else if (ti->ti_Tag == GTLV_ShowSelected)
            ti->ti_Data = gt_show_selected(ctx, (ULONG)ti->ti_Data);
        else if (ti->ti_Tag == GTLV_CallBack)
            ti->ti_Tag = TAG_IGNORE; /* A 68k Hook cannot render native nodes. */
        else if (display && ti->ti_Tag == GTSL_LevelFormat)
            format = ti;
        else if (ti->ti_Tag == GTSL_DispFunc)
        {
            /* makeslider uses the last occurrence, only at creation. */
            disp = ti;
            entry = (ULONG)ti->ti_Data;
            ti->ti_Tag = TAG_IGNORE;
            ti->ti_Data = 0;
        }
        else if ((ti->ti_Tag == GTCY_Labels || ti->ti_Tag == GTMX_Labels) && ti->ti_Data)
        {
            ULONG ma = host_to_m68k(ctx, (APTR)ti->ti_Data), n = 0, i;
            STRPTR *labels;
            while (n < 64 && m68k_read32(ctx, ma + n * 4)) n++;
            if ((labels = gfx_own(ctx, (n + 1) * sizeof(STRPTR))))
                for (i = 0; i < n; i++)
                    labels[i] = (STRPTR)m68k_to_host(ctx, m68k_read32(ctx, ma + i * 4));
            ti->ti_Data = (IPTR)labels;
        }
        /* The input handler would call the program's edit hook as native
           code. GTIN_EditHook is GTST_EditHook, and GT_SetGadgetAttrsA also
           passes string class tags on to the native gadget. */
        if (ti->ti_Tag == GTST_EditHook || ti->ti_Tag == STRINGA_EditHook)
        {
            ti->ti_Tag = TAG_IGNORE;
            ti->ti_Data = 0;
        }
    }
    if (display && disp && entry)
    {
        if (format && gt_level_needs_string(ctx, format->ti_Data))
        {
            static const char numeric[] = "%ld";
            format->ti_Data = (IPTR)numeric;
        }
        else
            *display = gt_disp_begin(ctx, ng, entry, disp);
    }
    return tags;
}

/* GENERIC_KIND gadgets are finished by the program in its mirror (imagery,
   activation, type): carry that over before the list goes into a window */
static void gt_generic_in(struct M68KEmuContext *ctx, ULONG mg)
{
    ULONG i, guard = 0;

    for (; mg && guard++ < M68KEMU_MAX_GADGETS; mg = m68k_read32(ctx, mg + M68K_GAD_NEXT))
    {
        struct Gadget *g;
        for (i = 0; i < ctx->num_gadmap && ctx->gadmap[i].m68k != mg; i++)
            ;
        if (i == ctx->num_gadmap || ctx->gadmap[i].gt != GENERIC_KIND + 1) continue;
        g = (struct Gadget *)ctx->gadmap[i].native;
        g->LeftEdge   = (WORD)m68k_read16(ctx, mg + M68K_GAD_LEFT);
        g->TopEdge    = (WORD)m68k_read16(ctx, mg + M68K_GAD_TOP);
        g->Width      = (WORD)m68k_read16(ctx, mg + M68K_GAD_WIDTH);
        g->Height     = (WORD)m68k_read16(ctx, mg + M68K_GAD_HEIGHT);
        g->Flags      = m68k_read16(ctx, mg + M68K_GAD_FLAGS);
        g->Activation = m68k_read16(ctx, mg + M68K_GAD_ACTIV);
        g->GadgetType = m68k_read16(ctx, mg + M68K_GAD_TYPE);
        if (!g->GadgetRender)
            g->GadgetRender = gadget_render_from_m68k(ctx, m68k_read32(ctx, mg + M68K_GAD_RENDER), (g->Flags & GFLG_GADGIMAGE) != 0);
        if (!g->SelectRender && (g->Flags & GFLG_GADGHIGHBITS) == GFLG_GADGHIMAGE)
            g->SelectRender = gadget_render_from_m68k(ctx, m68k_read32(ctx, mg + M68K_GAD_SELRENDER), (g->Flags & GFLG_GADGIMAGE) != 0);
    }
}

static void gt_generic_free(struct Gadget *g)
{
    BOOL img = (g->Flags & GFLG_GADGIMAGE) != 0;
    if (g->GadgetRender) { if (img) image_free(g->GadgetRender); else border_free(g->GadgetRender); }
    if (g->SelectRender) { if (img) image_free(g->SelectRender); else border_free(g->SelectRender); }
    g->GadgetRender = g->SelectRender = NULL;
}

/* -102: GT_FilterIMsg(A1=imsg): the generated thunk re-synced the message
   shadow, wiping the IAddress/IDCMPWindow GetMsg had translated */
static IPTR thunk_gadtools_GT_FilterIMsg_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct IntuiMessage *imsg = (struct IntuiMessage *)shadow_lookup(ctx, THUNK_A(1));
    struct IntuiMessage *r = imsg ? GT_FilterIMsg(imsg) : NULL;

    if (!r) return 0;
    return r == imsg ? THUNK_A(1) : imsg_to_m68k(ctx, r);
}

/* -108: GT_PostFilterIMsg(A1=modimsg) -> the original message */
static IPTR thunk_gadtools_GT_PostFilterIMsg_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *layout = shadow_find_layout("IntuiMessage");
    struct IntuiMessage *mod = (struct IntuiMessage *)shadow_lookup(ctx, THUNK_A(1));
    struct IntuiMessage *r = mod ? GT_PostFilterIMsg(mod) : NULL;
    UWORD i;

    if (!r) return 0;
    if (r == mod) return THUNK_A(1);
    /* the original keeps its own shadow; the filtered copy's goes */
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].native_ptr == r && ctx->shadow_map[i].type == layout->shadow_type)
        {
            ULONG orig = ctx->shadow_map[i].m68k_addr;
            shadow_destroy(ctx, layout, THUNK_A(1));
            return orig;
        }
    return imsg_to_m68k(ctx, r);
}

/* -114: CreateContext(A0=&glist) */
static IPTR thunk_gadtools_CreateContext_g(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mlist = THUNK_A(0), mg;
    struct Gadget *nlist = NULL, *g = CreateContext(&nlist);

    mg = g ? gt_mirror(ctx, g, 0, GENERIC_KIND, 0) : 0;
    if (m68k_in_mem(ctx, mlist, 4)) m68k_write32(ctx, mlist, mg);
    return mg;
}

/* -30: CreateGadgetA(D0=kind, A0=previous, A1=newGadget, A2=tags)
   m68k NewGadget: LeftEdge 0, TopEdge 2, Width 4, Height 6, GadgetText 8,
   TextAttr 12, GadgetID 16, Flags 18, VisualInfo 22, UserData 26 */
static IPTR thunk_gadtools_CreateGadgetA_g(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *prev = gadget_native(ctx, THUNK_A(0)), *g;
    struct GTDisplay *display = NULL;
    ULONG mng = THUNK_A(1), mg;
    struct NewGadget ng;
    struct TextAttr ta;
    struct TextFont *font = NULL;
    struct TagItem *tags;

    if (!prev || !m68k_in_mem(ctx, mng, 30)) return 0;
    ng.ng_LeftEdge   = (WORD)m68k_read16(ctx, mng + 0);
    ng.ng_TopEdge    = (WORD)m68k_read16(ctx, mng + 2);
    ng.ng_Width      = (WORD)m68k_read16(ctx, mng + 4);
    ng.ng_Height     = (WORD)m68k_read16(ctx, mng + 6);
    ng.ng_GadgetText = (CONST_STRPTR)m68k_to_host(ctx, m68k_read32(ctx, mng + 8));
    ng.ng_TextAttr   = textattr_in(ctx, m68k_read32(ctx, mng + 12), &ta) ? &ta : NULL;
    ng.ng_GadgetID   = m68k_read16(ctx, mng + 16);
    ng.ng_Flags      = m68k_read32(ctx, mng + 18);
    ng.ng_VisualInfo = m68k_to_host_or_shadow(ctx, m68k_read32(ctx, mng + 22));
    ng.ng_UserData   = (APTR)(IPTR)m68k_read32(ctx, mng + 26);

    /* GadTools only uses fonts already in memory; on AmigaOS IPrefs loads the
       Font.Prefs fonts programs ask for, on AROS they may still be on disk,
       or missing: then the screen's font stands in */
    if (ng.ng_TextAttr && !(font = OpenFont(ng.ng_TextAttr)) && !(font = OpenDiskFont(ng.ng_TextAttr)))
    {
        m68k_log(ctx, "%s: font %s/%d not found, using the screen font",
                 ctx->program_name[0] ? ctx->program_name : "68k program", ta.ta_Name, ta.ta_YSize);
        ng.ng_TextAttr = NULL;
    }
    tags = gt_tags_in(ctx, THUNK_A(2), &ng, THUNK_D(0) == SLIDER_KIND ? &display : NULL);
    g = CreateGadgetA(THUNK_D(0), prev, &ng, tags);
    if (font) CloseFont(font);
    if (ctx->trace_calls)
    {
        struct TagItem *t, *ts = tags;
        bug("[m68kemu] CreateGadget kind %lu id %u at %d,%d %dx%d vi %p ta %s/%d text '%s' flags %lx -> %p\n", (unsigned long)THUNK_D(0),
            ng.ng_GadgetID, ng.ng_LeftEdge, ng.ng_TopEdge, ng.ng_Width, ng.ng_Height, ng.ng_VisualInfo,
            ng.ng_TextAttr ? (char *)ng.ng_TextAttr->ta_Name : "-", ng.ng_TextAttr ? ng.ng_TextAttr->ta_YSize : 0,
            ng.ng_GadgetText ? (char *)ng.ng_GadgetText : "", (unsigned long)ng.ng_Flags, g);
        while (ts && (t = NextTagItem(&ts)))
            bug("[m68kemu]   tag %08lx = %p\n", (unsigned long)t->ti_Tag, (APTR)t->ti_Data);
    }
    gt_tags_done(ctx, g, tags);
    mg = g ? gt_mirror(ctx, g, THUNK_A(0), THUNK_D(0), display ? display->mirror : 0) : 0;
    if (display) gt_disp_finish(display, mg ? g : NULL);
    return mg;
}

/* -36: FreeGadgets(A0=glist) */
static IPTR thunk_gadtools_FreeGadgets_g(struct M68KEmuContext *ctx, void *cpu)
{
    struct Gadget *g = gt_gadget_native(ctx, THUNK_A(0)), *item;

    if (!g) return 0;
    /* Drop the mirrors for the list that native FreeGadgets will walk. */
    g = gadget_first(ctx, g);
    item = g;
    for (ULONG guard = 0; item && guard < M68KEMU_MAX_GADGETS; guard++)
    {
        ULONG i = gadget_index(ctx, item);
        if (i < ctx->num_gadmap)
            item = (struct Gadget *)ctx->gadmap[i].native;
        gt_labels_drop(ctx, item);
        gt_disp_drop(ctx, item);
        if (i < ctx->num_gadmap && ctx->gadmap[i].gt)
        {
            if (ctx->gadmap[i].gt == GENERIC_KIND + 1)
                gt_generic_free(item);
            if (ctx->gadmap[i].msi)
                M68KEmu_HeapFree(ctx, ctx->gadmap[i].msi,
                                 M68K_SIZEOF_STRINGINFO + gt_strinfo_stride(ctx->gadmap[i].msi_maxc) * 2);
            M68KEmu_HeapFree(ctx, ctx->gadmap[i].m68k, M68K_SIZEOF_GADGET);
            ctx->gadmap[i] = ctx->gadmap[--ctx->num_gadmap];
        }
        item = item->NextGadget;
    }
    FreeGadgets(g);
    return 0;
}

/* -42: GT_SetGadgetAttrsA(A0=gadget, A1=window, A2=req, A3=tags) */
static IPTR thunk_gadtools_GT_SetGadgetAttrsA_g(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mg = THUNK_A(0);
    struct Gadget *g = gadget_native(ctx, mg);
    struct Window *w = THUNK_A(1) ? (struct Window *)shadow_lookup(ctx, THUNK_A(1)) : NULL;
    struct TagItem *tags;

    if (!g) return 0;
    tags = gt_tags_in(ctx, THUNK_A(3), NULL, NULL);
    GT_SetGadgetAttrsA(g, w, NULL, tags);
    gt_tags_done(ctx, g, tags);
    m68k_write16(ctx, mg + M68K_GAD_FLAGS, GT_MIRROR_FLAGS(g->Flags));
    gt_strinfo_sync_gadget(ctx, mg);
    return 0;
}

/* -174: GT_GetGadgetAttrsA(A0=gadget, A1=window, A2=req, A3=tags) -> D0=count
   each ti_Data is the address of an m68k ULONG to fill */
static IPTR thunk_gadtools_GT_GetGadgetAttrsA_g(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mg = THUNK_A(0);
    struct Gadget *g = gadget_native(ctx, mg);
    struct Window *w = THUNK_A(1) ? (struct Window *)shadow_lookup(ctx, THUNK_A(1)) : NULL;
    struct TagItem tags[33];
    IPTR vals[32];
    ULONG dst[32], p = THUNK_A(3), n = 0, i, guard = 0;
    LONG r;

    if (!g) return 0;
    while (p && n < 32 && guard++ < 256)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);
        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag != TAG_IGNORE && tag != TAG_SKIP)
        {
            vals[n] = 0;
            dst[n] = v;
            tags[n].ti_Tag = tag;
            tags[n].ti_Data = (IPTR)&vals[n];
            n++;
        }
        p += (tag == TAG_SKIP) ? 8 * (v + 1) : 8;
    }
    tags[n].ti_Tag = TAG_DONE;
    r = GT_GetGadgetAttrsA(g, w, NULL, tags);
    gt_strinfo_sync_gadget(ctx, mg);
    for (i = 0; i < n; i++)
    {
        ULONG out = (ULONG)vals[i];
        if (tags[i].ti_Tag == GTLV_Labels && vals[i] != (IPTR)-1)
        {
            struct GTLabels *copy = *gt_labels_slot(ctx, g);
            out = (copy && vals[i] == (IPTR)&copy->list) ? copy->address : 0;
        }
        if (tags[i].ti_Tag == GTST_String)
        {
            ULONG mbuf = gt_strinfo_buf(ctx, mg);
            out = (vals[i] && mbuf) ? mbuf : 0;
        }
        if (m68k_in_mem(ctx, dst[i], 4)) m68k_write32(ctx, dst[i], out);
    }
    return (IPTR)r;
}

/* -126: GetVisualInfoA(A0=screen, A1=tags): an opaque native object, handed
   out as a handle - its raw address can fall inside the program's 32 MB */
static IPTR thunk_gadtools_GetVisualInfoA_h(struct M68KEmuContext *ctx, void *cpu)
{
    struct TagItem *tags = m68k_to_native_taglist(ctx, THUNK_A(1));
    APTR vi = GetVisualInfoA((struct Screen *)m68k_to_host_or_shadow(ctx, THUNK_A(0)), tags);
    if (tags) FreeVec(tags);
    return vi ? m68k_bptr_out(ctx, (BPTR)vi) : 0;
}

/* -132: FreeVisualInfo(A0=vi) */
static IPTR thunk_gadtools_FreeVisualInfo_h(struct M68KEmuContext *ctx, void *cpu)
{
    APTR vi = m68k_to_host_or_shadow(ctx, THUNK_A(0));
    if (vi && THUNK_A(0) >= M68KEMU_HANDLE_BASE)
    {
        FreeVisualInfo(vi);
        m68k_bptr_drop(ctx, THUNK_A(0));
    }
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_gadtools_manual[] = {
    { 102, thunk_gadtools_GT_FilterIMsg_m },
    { 108, thunk_gadtools_GT_PostFilterIMsg_m },
    { 114, thunk_gadtools_CreateContext_g },
    { 30,  thunk_gadtools_CreateGadgetA_g },
    { 36,  thunk_gadtools_FreeGadgets_g },
    { 42,  thunk_gadtools_GT_SetGadgetAttrsA_g },
    { 174, thunk_gadtools_GT_GetGadgetAttrsA_g },
    { 126, thunk_gadtools_GetVisualInfoA_h },
    { 132, thunk_gadtools_FreeVisualInfo_h },
    { 72, thunk_gadtools_GT_GetIMsg_t },
    { 78, thunk_gadtools_GT_ReplyIMsg_t },
    { 48, thunk_gadtools_CreateMenusA_t },
    { 54, thunk_gadtools_FreeMenus_t },
    { 60, thunk_gadtools_LayoutMenuItemsA_t },
    { 66, thunk_gadtools_LayoutMenusA_t },
};
const ULONG m68kemu_thunks_gadtools_manual_count = sizeof(m68kemu_thunks_gadtools_manual) / sizeof(m68kemu_thunks_gadtools_manual[0]);

/* intuition -150: ModifyIDCMP(A0=window, D0=flags): the UserPort may appear or go */
static IPTR thunk_intuition_ModifyIDCMP_p(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mw = THUNK_A(0);
    struct Window *w = (struct Window *)shadow_lookup(ctx, mw);
    BOOL r;

    if (!w) return FALSE;
    struct MsgPort *old = w->UserPort;
    window_userport_in(ctx, mw, w);
    if (!THUNK_D(0) && !idcmp_release_window(ctx, mw, w, w->UserPort ? w->UserPort : old, FALSE))
    {
        m68k_log(ctx, "ModifyIDCMP refused: device reply port still in use");
        return FALSE;
    }
    r = ModifyIDCMP(w, THUNK_D(0));
    m68k_write32(ctx, mw + M68K_WIN_IDCMPFLAGS, w->IDCMPFlags);
    window_userport_sync(ctx, mw, w);
    return r;
}

/* Intuition moves/sizes asynchronously: wait for the box to change, then
   refresh the shadow, since programs poll LeftEdge/Width after the call */
static void sync_window_box(struct M68KEmuContext *ctx, ULONG mw, struct Window *w,
                            WORD left, WORD top, WORD width, WORD height)
{
    for (int i = 0; i < 50; i++)
    {
        if (w->LeftEdge != left || w->TopEdge != top || w->Width != width || w->Height != height)
            break;
        Delay(1);
    }
    m68k_write16(ctx, mw + M68K_WIN_LEFTEDGE, (UWORD)w->LeftEdge);
    m68k_write16(ctx, mw + M68K_WIN_TOPEDGE,  (UWORD)w->TopEdge);
    grow_of(ctx, w, &width, &height);
    m68k_write16(ctx, mw + M68K_WIN_WIDTH,    (UWORD)(w->Width - width));
    m68k_write16(ctx, mw + M68K_WIN_HEIGHT,   (UWORD)(w->Height - height));
}

/* intuition -168: MoveWindow(A0=window, D0=dx, D1=dy) - Intuition only uses the low words */
static IPTR thunk_intuition_MoveWindow_w(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mw = THUNK_A(0);
    struct Window *w = (struct Window *)shadow_lookup(ctx, mw);
    WORD dx = (WORD)THUNK_D(0), dy = (WORD)THUNK_D(1);
    if (!w || (!dx && !dy)) return 0;

    WORD left = w->LeftEdge, top = w->TopEdge, width = w->Width, height = w->Height;
    MoveWindow(w, dx, dy);
    sync_window_box(ctx, mw, w, left, top, width, height);
    return 0;
}

/* intuition -288: SizeWindow(A0=window, D0=dx, D1=dy) - Intuition only uses the low words */
static IPTR thunk_intuition_SizeWindow_w(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mw = THUNK_A(0);
    struct Window *w = (struct Window *)shadow_lookup(ctx, mw);
    WORD dx = (WORD)THUNK_D(0), dy = (WORD)THUNK_D(1);
    if (!w || (!dx && !dy)) return 0;

    WORD left = w->LeftEdge, top = w->TopEdge, width = w->Width, height = w->Height;
    SizeWindow(w, dx, dy);
    sync_window_box(ctx, mw, w, left, top, width, height);
    return 0;
}

static CONST_STRPTR window_title_in(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr == 0xFFFFFFFFUL)
        return (CONST_STRPTR)~(IPTR)0;
    if (addr < ctx->mem_size)
        return m68k_to_host(ctx, addr);
    return m68k_to_host_or_shadow(ctx, addr);
}

/* -276: SetWindowTitles(A0=window, A1=windowTitle, A2=screenTitle) */
static IPTR thunk_intuition_SetWindowTitles_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    SetWindowTitles(w, window_title_in(ctx, THUNK_A(1)), window_title_in(ctx, THUNK_A(2)));
    return 0;
}

/* intuition -270: SetPointer(A0=window, A1=sprite, D0-D3=height, width, offsets) */
static IPTR thunk_intuition_SetPointer_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Window *w = (struct Window *)shadow_lookup(ctx, THUNK_A(0));
    ULONG data = THUNK_A(1);
    WORD height = (WORD)THUNK_D(0), width = (WORD)THUNK_D(1);
    WORD x = (WORD)THUNK_D(2), y = (WORD)THUNK_D(3);
    UWORD empty[2] = { 0, 0 };
    UWORD *sprite = NULL;

    if (!w) return 0;

    if (height >= 0)
    {
        /* Native skips the position/control pair, reads two words per row,
           and copies the pixels during the call. A zero-height sprite is blank. */
        ULONG words = 2 + 2 * (ULONG)height;
        ULONG bytes = words * sizeof(UWORD);
        if (m68k_in_mem(ctx, data, bytes))
        {
            if (height == 0)
                sprite = empty;
            else if ((sprite = AllocVec(bytes, MEMF_ANY)))
            {
                sprite[0] = sprite[1] = 0;
                for (ULONG i = 2; i < words; i++)
                    sprite[i] = m68k_read16(ctx, data + i * sizeof(UWORD));
            }
        }
    }

    SetPointer(w, sprite, height, width, x, y);
    if (sprite && sprite != empty) FreeVec(sprite);
    return 0;
}

/* intuition -138: InitRequester(A0=requester) */
static IPTR thunk_intuition_InitRequester_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG requester = THUNK_A(0);
    const struct M68KStructLayout *layout = shadow_find_layout("Requester");

    if (layout && m68k_in_mem(ctx, requester, layout->m68k_size))
        memset(ctx->mem + requester, 0, layout->m68k_size);
    return 0;
}

#define M68K_PREFS_SIZE 232
/* The 68k and the native Preferences have the same layout; only the byte
   order of their words and longs differs. */
typedef char M68K_Preferences_size_check[(sizeof(struct Preferences) == M68K_PREFS_SIZE) ? 1 : -1];

/* Turn the words and longs of a Preferences from host order into 68k
   order, or back. */
static void prefs_swap(struct Preferences *p)
{
#define PREF_WORD(member) p->member = AROS_WORD2BE((UWORD)p->member)
#define PREF_LONG(member) p->member = AROS_LONG2BE(p->member)
    PREF_WORD(BaudRate);
    PREF_LONG(KeyRptSpeed.tv_secs);
    PREF_LONG(KeyRptSpeed.tv_micro);
    PREF_LONG(KeyRptDelay.tv_secs);
    PREF_LONG(KeyRptDelay.tv_micro);
    PREF_LONG(DoubleClick.tv_secs);
    PREF_LONG(DoubleClick.tv_micro);
    for (ULONG i = 0; i < POINTERSIZE; i++)
        PREF_WORD(PointerMatrix[i]);
    PREF_WORD(color17);
    PREF_WORD(color18);
    PREF_WORD(color19);
    PREF_WORD(PointerTicks);
    PREF_WORD(color0);
    PREF_WORD(color1);
    PREF_WORD(color2);
    PREF_WORD(color3);
    PREF_WORD(ViewInitX);
    PREF_WORD(ViewInitY);
    PREF_WORD(EnableCLI);
    PREF_WORD(PrinterType);
    PREF_WORD(PrintPitch);
    PREF_WORD(PrintQuality);
    PREF_WORD(PrintSpacing);
    PREF_WORD(PrintLeftMargin);
    PREF_WORD(PrintRightMargin);
    PREF_WORD(PrintImage);
    PREF_WORD(PrintAspect);
    PREF_WORD(PrintShade);
    PREF_WORD(PrintThreshold);
    PREF_WORD(PaperSize);
    PREF_WORD(PaperLength);
    PREF_WORD(PaperType);
    PREF_WORD(PrintFlags);
    PREF_WORD(PrintMaxWidth);
    PREF_WORD(PrintMaxHeight);
    PREF_WORD(wb_Width);
    PREF_WORD(wb_Height);
#undef PREF_LONG
#undef PREF_WORD
}

/* GetPrefs and GetDefPrefs: A0=buffer, D0.w=size. The native calls compare
   the signed WORD with sizeof, so a negative size copies everything. */
static IPTR prefs_out(struct M68KEmuContext *ctx, void *cpu, BOOL defaults)
{
    ULONG addr = THUNK_A(0);
    ULONG size = (ULONG)(WORD)THUNK_D(0);
    struct Preferences prefs;

    if (size > M68K_PREFS_SIZE) size = M68K_PREFS_SIZE;
    if (!m68k_in_mem(ctx, addr, size) || m68k_guest_write_guarded(ctx, addr, size)) return 0;
    if (!size) return addr;
    if (defaults)
        GetDefPrefs(&prefs, sizeof(prefs));
    else
        GetPrefs(&prefs, sizeof(prefs));
    prefs_swap(&prefs);
    memcpy(ctx->mem + addr, &prefs, size);
    return addr;
}

/* intuition -126: GetDefPrefs(A0=buffer, D0=size) */
static IPTR thunk_intuition_GetDefPrefs_m(struct M68KEmuContext *ctx, void *cpu)
{
    return prefs_out(ctx, cpu, TRUE);
}

/* intuition -132: GetPrefs(A0=buffer, D0=size) */
static IPTR thunk_intuition_GetPrefs_m(struct M68KEmuContext *ctx, void *cpu)
{
    return prefs_out(ctx, cpu, FALSE);
}

/* intuition -324: SetPrefs(A0=buffer, D0=size, D1=inform). Native copies
   the first size bytes over the preferences it holds, and applies the key
   repeat rates, the pointer and the colours only when the size reaches
   them. Do the copy in 68k order over a snapshot and pass the program's
   size on, rounded up to a long: every long sits at a multiple of 4 and
   every word at an even offset, so the field holding the last byte is
   copied whole, and its other bytes come from the snapshot. */
static IPTR thunk_intuition_SetPrefs_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = THUNK_A(0);
    ULONG size = (LONG)THUNK_D(0) > 0 ? THUNK_D(0) : 0;
    struct Preferences prefs;

    if (size > M68K_PREFS_SIZE) size = M68K_PREFS_SIZE;
    if (!m68k_in_mem(ctx, addr, size)) return 0;
    if (!size) return addr;
    GetPrefs(&prefs, sizeof(prefs));
    prefs_swap(&prefs);
    memcpy(&prefs, ctx->mem + addr, size);
    prefs_swap(&prefs);
    SetPrefs(&prefs, (size + 3) & ~(ULONG)3, (BOOL)THUNK_D(1));
    return addr;
}

#undef M68K_PREFS_SIZE

/* intuition -522: LockPubScreenList() -> D0=list. A program walks the list
   and reads the names, so it gets a copy in its own memory: a 68k List,
   for each screen a 68k PubScreenNode of 30 bytes, then the names. The
   copy is taken while native holds the lock, and the lock is released
   before 68k code runs again: a program that stops between the two calls
   must not leave the list locked for everyone else. The copy is a
   snapshot: psn_VisitorCount is the count when it was taken, and
   psn_SigTask is always 0.

   psn_Screen must stay valid while the program holds the list, as on a
   native system where the lock keeps every screen open. A screen the
   program opened itself gets its address as it is. Any other screen in
   public state gets a visitor lock for as long as the copy lives, taken
   by name after the list is unlocked: LockPubScreen() can wait for the
   reply of a screen notification client, and that client may want the
   list. A screen that closed or was replaced in between, a screen in
   private state and screens past M68KEMU_MAX_PUBSCREEN_LOCKS read 0. */
static IPTR thunk_intuition_LockPubScreenList_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct { ULONG node; APTR screen; } wanted[M68KEMU_MAX_PUBSCREEN_LOCKS];
    UWORD num_wanted = 0;
    struct List *list;
    struct Node *node;
    ULONG count = 0, bytes = 0, copy;

    /* a second lock before the unlock sees the same copy */
    if (ctx->pubscreen_list)
    {
        ctx->pubscreen_locks++;
        return ctx->pubscreen_list;
    }

    list = LockPubScreenList();
    ForeachNode(list, node)
    {
        count++;
        if (node->ln_Name)
            bytes += strlen(node->ln_Name) + 1;
    }

    copy = M68KEmu_HeapAlloc(ctx, 14 + count * 30 + bytes, MEMF_CLEAR);
    if (copy)
    {
        ULONG dst = copy + 14, name = dst + count * 30, pred = copy;

        m68k_write32(ctx, copy, count ? dst : copy + 4);            /* lh_Head */
        ForeachNode(list, node)
        {
            struct PubScreenNode *psn = (struct PubScreenNode *)node;
            ULONG screen = 0;

            for (UWORD i = 0; i < ctx->num_shadows; i++)
                if (ctx->shadow_map[i].native_ptr == psn->psn_Screen &&
                    ctx->shadow_map[i].type == M68K_SHADOW_SCREEN)
                {
                    screen = ctx->shadow_map[i].m68k_addr;
                    break;
                }
            if (!screen && psn->psn_Screen && node->ln_Name &&
                !(psn->psn_Flags & PSNF_PRIVATE) && num_wanted < M68KEMU_MAX_PUBSCREEN_LOCKS)
            {
                wanted[num_wanted].node = dst;
                wanted[num_wanted].screen = psn->psn_Screen;
                num_wanted++;
            }

            m68k_write32(ctx, dst, --count ? dst + 30 : copy + 4);  /* ln_Succ */
            m68k_write32(ctx, dst + 4, pred);
            ctx->mem[dst + 8] = node->ln_Type;
            ctx->mem[dst + 9] = (UBYTE)node->ln_Pri;
            if (node->ln_Name)
            {
                ULONG len = strlen(node->ln_Name) + 1;

                memcpy(ctx->mem + name, node->ln_Name, len);
                m68k_write32(ctx, dst + 10, name);
                name += len;
            }
            m68k_write32(ctx, dst + 14, screen);
            m68k_write16(ctx, dst + 18, psn->psn_Flags);
            m68k_write16(ctx, dst + 20, 30);                        /* psn_Size */
            m68k_write16(ctx, dst + 22, (UWORD)psn->psn_VisitorCount);
            ctx->mem[dst + 28] = psn->psn_SigBit;
            pred = dst;
            dst += 30;
        }
        m68k_write32(ctx, copy + 8, pred);                          /* lh_TailPred */
        ctx->pubscreen_list = copy;
        ctx->pubscreen_locks = 1;
    }
    UnlockPubScreenList();

    /* the names are read from the copy: the native nodes may be gone */
    for (UWORD w = 0; w < num_wanted && ctx->num_pubscreen_locked < M68KEMU_MAX_PUBSCREEN_LOCKS; w++)
    {
        ULONG mname = m68k_read32(ctx, wanted[w].node + 10);
        struct Screen *scr = LockPubScreen((CONST_STRPTR)(ctx->mem + mname));
        ULONG ms = 0;

        if (!scr)
            continue;
        if (scr == wanted[w].screen)
            ms = shadow_create_by_name(ctx, "Screen", scr);
        if (!ms)
        {
            UnlockPubScreen(NULL, scr);
            continue;
        }
        ctx->pubscreen_locked[ctx->num_pubscreen_locked++] = scr;
        m68k_write32(ctx, wanted[w].node + 14, ms);
    }
    return copy;
}

/* The visitor locks the copy of the public screen list holds: at its last
   unlock, and when the program ends without it. The Screen shadows stay,
   as after UnlockPubScreen(). */
void m68k_pubscreen_list_release(struct M68KEmuContext *ctx)
{
    while (ctx->num_pubscreen_locked)
        UnlockPubScreen(NULL, (struct Screen *)ctx->pubscreen_locked[--ctx->num_pubscreen_locked]);
}

/* intuition -528: UnlockPubScreenList(): the last unlock frees the copy */
static IPTR thunk_intuition_UnlockPubScreenList_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (ctx->pubscreen_list && --ctx->pubscreen_locks == 0)
    {
        M68KEmu_HeapFree(ctx, ctx->pubscreen_list, 0);
        ctx->pubscreen_list = 0;
        m68k_pubscreen_list_release(ctx);
    }
    return 0;
}

/* intuition -492: SetEditHook(A0=hook) is not passed on. The hook would
   become the edit hook of every string gadget in the system, and the input
   handler would call its 68k code as native code. Answers no previous hook,
   so the program restores with NULL, which is not passed on either: native
   would put back the default hook over one another program installed. */
static IPTR thunk_intuition_SetEditHook_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

/* A callback can supply a different region. Do not apply newshape in
   its place when the program asked for a callback. */
static IPTR thunk_intuition_ChangeWindowShape_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (THUNK_A(2))
        return 0;
    return m68k_native_out(ctx, ChangeWindowShape(THUNK_PTR(0), THUNK_PTR(1), NULL));
}

/* Intuition writes into the decorator and keeps its native classes. */
static IPTR thunk_intuition_ChangeDecoration_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

static IPTR thunk_intuition_StartScreenNotifyTagList_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct TagItem *tags = m68k_to_native_taglist(ctx, THUNK_A(0));
    APTR notify = NULL;

    if (!tags)
        return 0;
    /* A port or signal task takes precedence over the hook. Do not
       register a hook-only request without a way to deliver it. */
    if (!GetTagData(SNA_Hook, 0, tags) || GetTagData(SNA_MsgPort, 0, tags) ||
        GetTagData(SNA_SigTask, 0, tags))
    {
        for (struct TagItem *t = tags; t->ti_Tag != TAG_DONE; t++)
            if (t->ti_Tag == SNA_Hook && t->ti_Data)
            {
                t->ti_Tag = TAG_IGNORE;
                t->ti_Data = 0;
            }
        notify = StartScreenNotifyTagList(tags);
    }
    FreeVec(tags);
    return m68k_native_out(ctx, notify);
}

const struct M68KThunkEntry m68kemu_thunks_intuition_manual[] = {
    { 858, thunk_intuition_ChangeWindowShape_m },
    { 912, thunk_intuition_ChangeDecoration_m },
    { 924, thunk_intuition_StartScreenNotifyTagList_m },
    { 84,  thunk_intuition_CurrentTime_m },
    { 126, thunk_intuition_GetDefPrefs_m },
    { 132, thunk_intuition_GetPrefs_m },
    { 138, thunk_intuition_InitRequester_m },
    { 324, thunk_intuition_SetPrefs_m },
    { 618, thunk_intuition_DrawImageState_m },
    { 474, thunk_intuition_QueryOverscan_m },
    { 492, thunk_intuition_SetEditHook_m },
    { 264, thunk_intuition_SetMenuStrip_t },
    { 702, thunk_intuition_SetMenuStrip_t },
    { 54,  thunk_intuition_ClearMenuStrip_t },
    { 144, thunk_intuition_ItemAddress_t },
    { 192, thunk_intuition_OnMenu_t },
    { 180, thunk_intuition_OffMenu_t },
    { 438, thunk_intuition_AddGList_t },
    { 42,  thunk_intuition_AddGadget_t },
    { 432, thunk_intuition_RefreshGList_t },
    { 222, thunk_intuition_RefreshGadgets_t },
    { 444, thunk_intuition_RemoveGList_t },
    { 228, thunk_intuition_RemoveGadget_t },
    { 156, thunk_intuition_ModifyProp_t },
    { 468, thunk_intuition_NewModifyProp_t },
    { 186, thunk_intuition_OnGadget_t },
    { 174, thunk_intuition_OffGadget_t },
    { 462, thunk_intuition_ActivateGadget_t },
    { 216, thunk_intuition_PrintIText },
    { 330, thunk_intuition_IntuiTextLength },
    { 114, thunk_intuition_DrawImage },
    { 624, thunk_intuition_PointInImage_m },
    { 630, thunk_intuition_EraseImage_m },
    { 108, thunk_intuition_DrawBorder },
    { 204, thunk_intuition_OpenWindow },
    { 240, thunk_intuition_Request_t },
    { 120, thunk_intuition_EndRequest_t },
    { 258, thunk_intuition_SetDMRequest_t },
    { 48,  thunk_intuition_ClearDMRequest_t },
    { 348, thunk_intuition_AutoRequest },
    { 360, thunk_intuition_BuildSysRequest },
    { 396, thunk_intuition_AllocRemember },
    { 408, thunk_intuition_FreeRemember },
    { 588, thunk_intuition_EasyRequestArgs },
    { 594, thunk_intuition_BuildEasyRequestArgs },
    { 600, thunk_intuition_SysReqHandler_m },
    { 372, thunk_intuition_FreeSysRequest_m },
    { 426, thunk_intuition_GetScreenData_m },
    { 636, m68k_NewObjectA },
    { 690, thunk_intuition_GetScreenDrawInfo_m },
    { 696, thunk_intuition_FreeScreenDrawInfo_m },
    { 678, m68k_MakeClass },
    { 684, m68k_AddClass },
    { 708, m68k_RemoveClass },
    { 714, m68k_FreeClass },
    { 666, m68k_NextObject },
    { 672, m68k_FindClass },
    { 642, m68k_DisposeObject },
    { 648, m68k_SetAttrsA },
    { 654, m68k_GetAttr },
    { 660, m68k_SetGadgetAttrsA },
    { 810, m68k_DoGadgetMethodA },
    { 606, thunk_intuition_OpenWindowTagList },
    { 72, thunk_intuition_CloseWindow },
    { 198, thunk_intuition_OpenScreen },
    { 612, thunk_intuition_OpenScreenTagList },
    { 66, thunk_intuition_CloseScreen },
    { 78, thunk_intuition_CloseWorkBench_m },
    { 150, thunk_intuition_ModifyIDCMP_p },
    { 168, thunk_intuition_MoveWindow_w },
    { 270, thunk_intuition_SetPointer_m },
    { 276, thunk_intuition_SetWindowTitles_m },
    { 288, thunk_intuition_SizeWindow_w },
    { 522, thunk_intuition_LockPubScreenList_m },
    { 528, thunk_intuition_UnlockPubScreenList_m },
    { 0, NULL }
};
const ULONG m68kemu_thunks_intuition_manual_count = sizeof(m68kemu_thunks_intuition_manual) / sizeof(m68kemu_thunks_intuition_manual[0]);

/* graphics -192: LoadRGB4(A0=vp, A1=colors, D0=count) */
static IPTR thunk_gfx_LoadRGB4(struct M68KEmuContext *ctx, void *cpu)
{
    struct ViewPort *vp = (struct ViewPort *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    ULONG m68k_colors = THUNK_A(1);
    LONG count = (WORD)(THUNK_D(0) & 0xFFFF);      /* D0.W: assembler callers leave the high word dirty */
    if (!vp || !m68k_colors || count <= 0) return 0;
    if (count > 256) count = 256;
    /* Byte-swap big-endian m68k UWORDs to native */
    UWORD *native_colors = (UWORD *)AllocMem(count * sizeof(UWORD), 0);
    if (!native_colors) return 0;
    for (LONG i = 0; i < count; i++)
        native_colors[i] = m68k_read16(ctx, m68k_colors + i * 2);
    if (ctx->trace_calls)
    {
        bug("[m68kemu] LoadRGB4 vp %08lx count %ld:", (unsigned long)THUNK_A(0), (long)count);
        for (LONG i = 0; i < count && i < 32; i++) bug(" %03x", native_colors[i]);
        bug("\n");
    }
    LoadRGB4(vp, native_colors, count);
    FreeMem(native_colors, count * sizeof(UWORD));
    return 0;
}

/* exec -204: AllocAbs(D0=byteSize, A1=location): in the program's memory,
   never at the host address of the same value */
static IPTR thunk_exec_AllocAbs_m(struct M68KEmuContext *ctx, void *cpu)
{
    return M68KEmu_HeapAllocAbs(ctx, THUNK_D(0), THUNK_A(1));
}

/* exec -648: CacheControl(D0=bits, D1=mask) -> D0=old bits. The program
   sees a 68040's cache control: instruction and data cache and copyback
   can be switched, the 020/030-only bits (freeze, burst) never stick, the
   clear bits only clear. There is no cache behind it to switch. */
#define M68K_CACR_040 (CACRF_EnableI | CACRF_EnableD | CACRF_CopyBack)

static IPTR thunk_exec_CacheControl_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG bits = THUNK_D(0), mask = THUNK_D(1), old = ctx->cacr;

    ctx->cacr = (old & ~(mask & M68K_CACR_040)) | (bits & mask & M68K_CACR_040);
    return old;
}

/* Allocate() and Deallocate() on a classic private MemHeader. Its bounds
   fields need not be initialized: Exec's private-pool example sets only
   mh_First and mh_Free. Validate the actual chunks in containment instead.
   A chunk and each rounded allocation are multiples of eight bytes. */
#define M68K_MEM_BLOCKSIZE 8

static BOOL memheader_range(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    return ctx->mem && addr && addr < ctx->mem_size && size <= ctx->mem_size - addr;
}

static BOOL memheader_write(struct M68KEmuContext *ctx, ULONG addr)
{
    return memheader_range(ctx, addr, 4) && m68k_write_allowed(ctx, addr);
}

/* Both spans have already passed memheader_range(), so their ends fit. */
static BOOL memheader_overlap(ULONG a, ULONG asize, ULONG b, ULONG bsize)
{
    return a < b + bsize && b < a + asize;
}

struct MemHeaderScan
{
    ULONG available;
    ULONG prev, prev_bytes;
    ULONG chunk, bytes, next;
};

/* Find the first fit (block == 0) or free insertion point while validating
   the list. Keep its neighbours so neither caller walks the list again.
   The tail is checked before mutation, even after an early fit. */
static BOOL memheader_scan(struct M68KEmuContext *ctx, ULONG mh,
                           ULONG size, ULONG block, struct MemHeaderScan *scan)
{
    ULONG mc, next, end = 0, sum = 0, prev = 0, prev_bytes = 0;
    ULONG left = ctx->mem_size / M68K_MEM_BLOCKSIZE;
    BOOL selected = FALSE;

    if (!memheader_range(ctx, mh, M68K_SIZEOF_MEMHEADER) ||
        !memheader_write(ctx, mh + M68K_MH_FIRST) ||
        !memheader_write(ctx, mh + M68K_MH_FREE))
        return FALSE;
    memset(scan, 0, sizeof(*scan));
    scan->available = m68k_read32(ctx, mh + M68K_MH_FREE);
    for (mc = m68k_read32(ctx, mh + M68K_MH_FIRST); mc; mc = next)
    {
        ULONG bytes;

        if (!left || (mc & (M68K_MEM_BLOCKSIZE - 1)) || mc < end ||
            !memheader_range(ctx, mc, M68K_MEM_BLOCKSIZE))
            return FALSE;
        --left;
        bytes = m68k_read32(ctx, mc + 4);
        next = m68k_read32(ctx, mc);
        if (!bytes || (bytes & (M68K_MEM_BLOCKSIZE - 1)) ||
            !memheader_range(ctx, mc, bytes) ||
            memheader_overlap(mc, bytes, mh, M68K_SIZEOF_MEMHEADER) ||
            !memheader_write(ctx, mc) || !memheader_write(ctx, mc + 4) ||
            bytes > scan->available - sum)
            return FALSE;
        sum += bytes;
        end = mc + bytes;
        if (!selected && (block ? mc >= block : bytes >= size))
        {
            scan->prev = prev;
            scan->prev_bytes = prev_bytes;
            scan->chunk = mc;
            scan->bytes = bytes;
            scan->next = next;
            selected = TRUE;
        }
        prev = mc;
        prev_bytes = bytes;
    }
    if (!selected)
    {
        scan->prev = prev;
        scan->prev_bytes = prev_bytes;
    }
    /* Exec permits an overstated mh_Free. The running sum is bounded by
       it above; it need not equal it. Preserve the caller's surplus. */
    return TRUE;
}

/* exec -186: Allocate(A0=memHeader, D0=byteSize) -> D0=block */
static IPTR thunk_exec_Allocate_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mh = THUNK_A(0), size = THUNK_D(0), link;
    struct MemHeaderScan scan;

    if (!size || size > (ULONG)-1 - (M68K_MEM_BLOCKSIZE - 1))
        return 0;
    size = (size + M68K_MEM_BLOCKSIZE - 1) & ~(ULONG)(M68K_MEM_BLOCKSIZE - 1);
    if (!memheader_scan(ctx, mh, size, 0, &scan) ||
        scan.available < size || !scan.chunk)
        return 0;
    link = scan.prev ? scan.prev : mh + M68K_MH_FIRST;
    if (scan.bytes == size)
        m68k_write32(ctx, link, scan.next);
    else
    {
        ULONG tail = scan.chunk + size;

        if (!memheader_write(ctx, tail) || !memheader_write(ctx, tail + 4))
            return 0;
        m68k_write32(ctx, tail, scan.next);
        m68k_write32(ctx, tail + 4, scan.bytes - size);
        m68k_write32(ctx, link, tail);
    }
    m68k_write32(ctx, mh + M68K_MH_FREE, scan.available - size);
    return scan.chunk;
}

/* exec -192: Deallocate(A0=memHeader, A1=block, D0=byteSize). As Exec,
   include the whole caller span when rounding its start down and end up. */
static IPTR thunk_exec_Deallocate_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mh = THUNK_A(0), blk = THUNK_A(1), size = THUNK_D(0), offset;
    ULONG end, freed, insert, next;
    struct MemHeaderScan scan;

    if (!blk || !size)
        return 0;
    offset = blk & (M68K_MEM_BLOCKSIZE - 1);
    if (size > (ULONG)-1 - offset - (M68K_MEM_BLOCKSIZE - 1))
        return 0;
    size = (size + offset + M68K_MEM_BLOCKSIZE - 1) & ~(ULONG)(M68K_MEM_BLOCKSIZE - 1);
    blk &= ~(ULONG)(M68K_MEM_BLOCKSIZE - 1);
    if (!memheader_range(ctx, blk, size) ||
        !memheader_scan(ctx, mh, 0, blk, &scan) ||
        memheader_overlap(blk, size, mh, M68K_SIZEOF_MEMHEADER) ||
        size > (ULONG)-1 - scan.available)
        return 0;
    end = blk + size;
    freed = size;
    if ((scan.prev && blk < scan.prev + scan.prev_bytes) ||
        (scan.chunk && end > scan.chunk))
        return 0;                       /* overlap, including a double free */

    insert = blk;
    next = scan.chunk;
    if (scan.chunk && scan.chunk == end)
    {
        if (scan.bytes > (ULONG)-1 - size)
            return 0;
        size += scan.bytes;
        next = scan.next;
    }
    if (scan.prev && scan.prev + scan.prev_bytes == blk)
    {
        if (scan.prev_bytes > (ULONG)-1 - size)
            return 0;
        insert = scan.prev;
        size += scan.prev_bytes;
    }
    if (!memheader_write(ctx, insert) || !memheader_write(ctx, insert + 4))
        return 0;

    m68k_write32(ctx, insert, next);
    m68k_write32(ctx, insert + 4, size);
    if (insert != scan.prev)
        m68k_write32(ctx, scan.prev ? scan.prev : mh + M68K_MH_FIRST, insert);
    m68k_write32(ctx, mh + M68K_MH_FREE, scan.available + freed);
    return 0;
}

/* -960: GetBitMapAttr(A0=bitmap, D1=attribute): a native bitmap answers for
   itself; a BitMap in the program's memory (its own, or a screen's 68k
   view) from its fields. The sc_BitMap of a screen opened on the program's
   own BitMap holds that BitMap's header, so it answers from its fields
   too, not from the native screen's bitmap. */
static IPTR thunk_gfx_GetBitMapAttr_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mb = THUNK_A(0), attr = THUNK_D(1);
    struct BitMap *bm = NULL;

    if (!ctx->cbm_screen || mb < M68K_SCR_BITMAP ||
        shadow_lookup(ctx, mb - M68K_SCR_BITMAP) != ctx->cbm_screen)
        bm = m68k_bitmap_in(ctx, mb, NULL);

    if (bm)
        return GetBitMapAttr(bm, attr);
    if (!m68k_in_mem(ctx, mb, 40))
        return 0;
    switch (attr)
    {
    case BMA_HEIGHT: return m68k_read16(ctx, mb + 2);
    case BMA_DEPTH:  return ctx->mem[mb + 5];
    case BMA_WIDTH:  /* as graphics answers: an interleaved row holds every plane */
        if ((ctx->mem[mb + 4] & BMF_INTERLEAVED) && ctx->mem[mb + 5])
            return (ULONG)m68k_read16(ctx, mb) * 8 / ctx->mem[mb + 5];
        return (ULONG)m68k_read16(ctx, mb) * 8;
    case BMA_FLAGS:  return ctx->mem[mb + 4] & (BMF_DISPLAYABLE | BMF_INTERLEAVED | BMF_STANDARD);
    }
    return 0;
}

/* -198: InitRastPort(A1=rp) and -390: InitBitMap(A0=bm, D0=depth, D1=w, D2=h)
   on structures in the program's memory: the 68k layouts, as exec's
   graphics.library fills them (the native ones are larger) */
static IPTR thunk_gfx_InitRastPort_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mrp = THUNK_A(1);

    if (!m68k_in_mem(ctx, mrp, 100))
        return 0;
    /* a window's or screen's RastPort keeps its fields */
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mrp && ctx->shadow_map[i].type != SHADOW_OWNRP)
            return 0;
    memset(ctx->mem + mrp, 0, 100);
    ctx->mem[mrp + 24] = 0xFF;                          /* Mask */
    ctx->mem[mrp + 25] = 0xFF;                          /* FgPen -1 */
    ctx->mem[mrp + 27] = 0xFF;                          /* AOlPen -1 */
    ctx->mem[mrp + 28] = JAM2;                          /* DrawMode */
    m68k_write16(ctx, mrp + 34, 0xFFFF);                /* LinePtrn */
    m68k_write16(ctx, mrp + 48, 1);                     /* PenWidth */
    m68k_write16(ctx, mrp + 50, 1);                     /* PenHeight */
    if (GfxBase->DefaultFont)
    {
        struct TextFont *tf = GfxBase->DefaultFont;
        m68k_write32(ctx, mrp + 52, shadow_create_by_name(ctx, "TextFont", tf));
        m68k_write16(ctx, mrp + 58, tf->tf_YSize);
        m68k_write16(ctx, mrp + 60, tf->tf_XSize);
        m68k_write16(ctx, mrp + 62, tf->tf_Baseline);
    }
    return 0;
}

static IPTR thunk_gfx_InitBitMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mb = THUNK_A(0);

    if (!m68k_in_mem(ctx, mb, 40) || shadow_lookup(ctx, mb))
        return 0;
    m68k_write16(ctx, mb, (UWORD)(((THUNK_D(1) + 15) >> 4) << 1));   /* BytesPerRow */
    m68k_write16(ctx, mb + 2, (UWORD)THUNK_D(2));                     /* Rows */
    ctx->mem[mb + 4] = 0;                                             /* Flags */
    ctx->mem[mb + 5] = (UBYTE)THUNK_D(0);                             /* Depth */
    m68k_write16(ctx, mb + 6, 0);
    return 0;
}

/* -606: BltBitMapRastPort(A0=srcBitMap, D0/D1=src, A1=destRP, D2/D3=dest, D4/D5=size, D6=minterm) */
static IPTR thunk_gfx_BltBitMapRastPort_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap scratch, *src = m68k_bitmap_in(ctx, THUNK_A(0), &scratch);
    struct RastPort *dst = resolve_rp(ctx, THUNK_A(1));

    if (src && dst)
        BltBitMapRastPort(src, (WORD)THUNK_D(0), (WORD)THUNK_D(1), dst, (WORD)THUNK_D(2), (WORD)THUNK_D(3),
                          (WORD)THUNK_D(4), (WORD)THUNK_D(5), (UBYTE)THUNK_D(6));
    return 0;
}

/* -636: BltMaskBitMapRastPort(A0=srcBitMap, D0/D1=src, A1=destRP, D2/D3=dest, D4/D5=size,
   D6=minterm, A2=bltMask): the mask is a plane in the program's memory */
static IPTR thunk_gfx_BltMaskBitMapRastPort_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap scratch, *src = m68k_bitmap_in(ctx, THUNK_A(0), &scratch);
    struct RastPort *dst = resolve_rp(ctx, THUNK_A(1));
    ULONG mask = THUNK_A(2);

    if (src && dst && mask && mask < ctx->mem_size)
        BltMaskBitMapRastPort(src, (WORD)THUNK_D(0), (WORD)THUNK_D(1), dst, (WORD)THUNK_D(2), (WORD)THUNK_D(3),
                              (WORD)THUNK_D(4), (WORD)THUNK_D(5), (UBYTE)THUNK_D(6), (PLANEPTR)(ctx->mem + mask));
    else if (src && dst && !mask)
        BltBitMapRastPort(src, (WORD)THUNK_D(0), (WORD)THUNK_D(1), dst, (WORD)THUNK_D(2), (WORD)THUNK_D(3),
                          (WORD)THUNK_D(4), (WORD)THUNK_D(5), (UBYTE)THUNK_D(6));
    return 0;
}

/* -552: ClipBlit(A0=srcRP, D0/D1=src, A1=destRP, D2/D3=dest, D4/D5=size, D6=minterm) */
static IPTR thunk_gfx_ClipBlit_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *src = resolve_rp(ctx, THUNK_A(0));
    struct RastPort *dst = resolve_rp(ctx, THUNK_A(1));

    if (!src || !dst)
        return 0;
    ClipBlit(src, (WORD)THUNK_D(0), (WORD)THUNK_D(1), dst, (WORD)THUNK_D(2), (WORD)THUNK_D(3),
             (WORD)THUNK_D(4), (WORD)THUNK_D(5), (UBYTE)THUNK_D(6));
    return 0;
}

/* -36: BltTemplate(A0=source, D0=xSrc, D1=srcMod, A1=destRP, D2/D3=dest, D4/D5=size):
   the template is bytes in the program's memory, read as they are */
static IPTR thunk_gfx_BltTemplate_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *dst = resolve_rp(ctx, THUNK_A(1));
    PLANEPTR src = (PLANEPTR)m68k_to_host(ctx, THUNK_A(0));

    if (!dst || !src)
        return 0;
    BltTemplate(src, (WORD)THUNK_D(0), (WORD)THUNK_D(1), dst, (WORD)THUNK_D(2), (WORD)THUNK_D(3),
                (WORD)THUNK_D(4), (WORD)THUNK_D(5));
    rp_state_out(ctx, THUNK_A(1), dst, FALSE);
    return 0;
}

/* Only AllocBitMap owns these native bitmaps. Keep the original raster
   pointers for FreeBitMap; while the bitmap lives, native and 68k code use
   the same copied plane bytes. Datatype snapshots keep their own owner. */
struct M68KBitmapPlanes
{
    struct M68KBitmapPlanes *next;
    struct BitMap *native;
    ULONG m68k, planes, planesize;
    PLANEPTR saved[8];
};

static BOOL bitmap_allocate_planes(struct M68KEmuContext *ctx, ULONG m, struct BitMap *bm)
{
    struct M68KBitmapPlanes *p;
    ULONG plane;

    if (!m68k_bitmap_classic_planar(bm))
        return TRUE;
    if (!(p = AllocVec(sizeof(*p), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    if (!m68k_bitmap_snapshot(ctx, &p->planes, &p->planesize, m, bm))
    {
        FreeVec(p);
        return FALSE;
    }
    p->native = bm;
    p->m68k = m;
    plane = (ULONG)bm->BytesPerRow * bm->Rows;
    for (int i = 0; i < 8; i++)
    {
        p->saved[i] = bm->Planes[i];
        if (i < bm->Depth)
            bm->Planes[i] = ctx->mem + p->planes + i * plane;
    }
    p->next = ctx->bitmap_planes;
    ctx->bitmap_planes = p;
    return TRUE;
}

static void bitmap_restore_planes(struct M68KEmuContext *ctx, struct M68KBitmapPlanes *p, BOOL copy)
{
    struct BitMap *bm = p->native;
    ULONG plane = (ULONG)bm->BytesPerRow * bm->Rows;

    for (int i = 0; i < 8; i++)
    {
        if (copy && i < bm->Depth && p->saved[i] && p->saved[i] != (PLANEPTR)-1)
            CopyMem(ctx->mem + p->planes + i * plane, p->saved[i], plane);
        bm->Planes[i] = p->saved[i];
    }
}

static void bitmap_release_planes(struct M68KEmuContext *ctx, const struct BitMap *bm, BOOL copy)
{
    struct M68KBitmapPlanes **link = &ctx->bitmap_planes;

    while (*link)
    {
        struct M68KBitmapPlanes *p = *link;

        if (p->native == bm)
        {
            bitmap_restore_planes(ctx, p, copy);
            for (int i = 0; i < 8; i++)
                m68k_write32(ctx, p->m68k + 8 + 4 * i, 0);
            *link = p->next;
            M68KEmu_HeapFree(ctx, p->planes, p->planesize);
            FreeVec(p);
            return;
        }
        link = &p->next;
    }
}

/* A native owner can call FreeBitMap directly, so it must receive the
   original rasters with the current pixels before it sees the bitmap. */
void m68k_bitmap_detach(struct M68KEmuContext *ctx, struct BitMap *bm)
{
    bitmap_release_planes(ctx, bm, TRUE);
}

/* At teardown, before the program's memory goes: a bitmap the program did
   not free keeps living natively, as it did before, so give it back its own
   rasters with what the program last drew in them. */
void m68k_bitmap_cleanup(struct M68KEmuContext *ctx)
{
    while (ctx->bitmap_planes)
    {
        struct M68KBitmapPlanes *p = ctx->bitmap_planes;

        bitmap_restore_planes(ctx, p, TRUE);
        ctx->bitmap_planes = p->next;
        FreeVec(p);
    }
}

/* -918: AllocBitMap(D0=w, D1=h, D2=depth, D3=flags, A0=friend): the friend may
   be a screen's m68k view or the program's own BitMap */
static IPTR thunk_gfx_AllocBitMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap scratch, *friend = m68k_bitmap_in(ctx, THUNK_A(0), &scratch);
    struct BitMap *bitmap;
    ULONG result;

    bitmap = AllocBitMap(THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), friend);
    if (!bitmap)
        return 0;
    /* As in the generated thunk, return a guest struct, not a native pointer. */
    result = shadow_create_by_name(ctx, "BitMap", bitmap);
    if (result && !bitmap_allocate_planes(ctx, result, bitmap))
    {
        shadow_destroy(ctx, shadow_find_layout("BitMap"), result);
        result = 0;
    }
    if (!result)
        FreeBitMap(bitmap);
    else
    {
        /* Preserve the native metadata even for chunky/RTG bitmaps; only
           classic planar bitmaps above have CPU-accessible planes. */
        ctx->mem[result + 4] = bitmap->Flags;
        ctx->mem[result + 5] = bitmap->Depth;
    }
    return result;
}

/* -924: FreeBitMap(A0=bm): what AllocBitMap() above gave the program, and
   nothing else. The guest BitMap leaves the registry and the program's
   memory together with its native bitmap. NULL, a handle, a screen's
   bitmap, a BitMap in the program's own memory and an address freed before
   are not the program's to free here, and are not passed on. */
static IPTR thunk_gfx_FreeBitMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *layout = shadow_find_layout("BitMap");
    ULONG mb = THUNK_A(0);

    for (UWORD i = 0; mb && layout && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mb)
        {
            if (ctx->shadow_map[i].type == layout->shadow_type)
            {
                struct BitMap *bitmap = (struct BitMap *)ctx->shadow_map[i].native_ptr;

                bitmap_release_planes(ctx, bitmap, FALSE);
                shadow_destroy(ctx, layout, mb);
                FreeBitMap(bitmap);
            }
            break;
        }
    return 0;
}

/* -1020: AllocSpriteDataA(A2=bitmap, A1=tagList) -> D0=ExtSprite handle.
   Parse SPRITEA_* tags directly as numbers, resolve a 68k BitMap via
   m68k_bitmap_in() when SPRITEA_OldDataFormat is absent or FALSE, and copy
   big-endian old-format sprite words into host order when TRUE. */
static IPTR thunk_gfx_AllocSpriteDataA_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mbm = THUNK_A(2), mtags = THUNK_A(1);
    struct TagItem tags[7];
    ULONG ntags = 0, height = 0;
    BOOL have_width = FALSE, have_xrep = FALSE, have_yrep = FALSE;
    BOOL have_height = FALSE, have_attached = FALSE, have_old = FALSE;
    BOOL old_data = FALSE;
    ULONG width = 0, attached = 0;
    LONG xrep = 0, yrep = 0;
    struct ExtSprite *ret = NULL;

    if (!mbm)
        return 0;
    if (mtags)
    {
        ULONG state = mtags, ti, guard = 0;
        if (!m68k_in_mem(ctx, mtags, 8))
            return 0;
        while ((ti = m68k_next_tag(ctx, &state)) != 0)
        {
            ULONG tag, data;
            if (++guard > 1024)
                return 0;
            tag = m68k_read32(ctx, ti);
            data = m68k_read32(ctx, ti + 4);
            switch (tag)
            {
            case SPRITEA_Width:         have_width = TRUE; width = data; break;
            case SPRITEA_XReplication:  have_xrep = TRUE; xrep = (LONG)data; break;
            case SPRITEA_YReplication:  have_yrep = TRUE; yrep = (LONG)data; break;
            case SPRITEA_OutputHeight:  have_height = TRUE; height = data; break;
            /* native fails as soon as any of these items is non-zero */
            case SPRITEA_Attached:      have_attached = TRUE; if (data) attached = data; break;
            case SPRITEA_OldDataFormat: have_old = TRUE; old_data = (data != 0); break;
            default: break;
            }
        }
        /* Native AllocSpriteDataA() shifts SCALE_NORMAL by +/-xrep and +/-yrep;
           reject out-of-range replication values before they hit shift UB or 0. */
        if ((have_xrep && (xrep < -2 || xrep > 2)) ||
            (have_yrep && (yrep < -2 || yrep > 2)))
            return 0;
        if (have_width)                { tags[ntags].ti_Tag = SPRITEA_Width;         tags[ntags++].ti_Data = (IPTR)width; }
        if (have_xrep)                 { tags[ntags].ti_Tag = SPRITEA_XReplication;  tags[ntags++].ti_Data = (IPTR)xrep; }
        if (have_yrep)                 { tags[ntags].ti_Tag = SPRITEA_YReplication;  tags[ntags++].ti_Data = (IPTR)yrep; }
        if (have_height)               { tags[ntags].ti_Tag = SPRITEA_OutputHeight;  tags[ntags++].ti_Data = (IPTR)height; }
        if (have_attached)             { tags[ntags].ti_Tag = SPRITEA_Attached;      tags[ntags++].ti_Data = (IPTR)attached; }
        if (have_old)                  { tags[ntags].ti_Tag = SPRITEA_OldDataFormat; tags[ntags++].ti_Data = old_data; }
        tags[ntags].ti_Tag = TAG_DONE;
        tags[ntags].ti_Data = 0;
    }

    if (old_data)
    {
        ULONG nwords, i;
        UWORD *words;

        if (height > 0xFFFF)
            return 0;
        nwords = 2 + 2 * (height ? height : 1);
        if (!m68k_in_mem(ctx, mbm, nwords * 2))
            return 0;
        words = (UWORD *)AllocVec(nwords * sizeof(UWORD), MEMF_ANY);
        if (!words)
            return 0;
        for (i = 0; i < nwords; i++)
            words[i] = m68k_read16(ctx, mbm + i * 2);
        ret = AllocSpriteDataA((struct BitMap *)(void *)words, mtags ? tags : NULL);
        FreeVec(words);
    }
    else
    {
        struct BitMap scratch, *bm = m68k_bitmap_in(ctx, mbm, &scratch);
        if (!bm)
            return 0;
        /* Native AllocSpriteDataA() scales a plain 68k BitMap through
           BitMapScale(), which walks all Depth planes without bounds checks. */
        if (bm == &scratch)
        {
            ULONG plane_size = (ULONG)scratch.BytesPerRow * scratch.Rows;
            if (!plane_size || !scratch.Depth)
                return 0;
            for (ULONG i = 0; i < scratch.Depth; i++)
            {
                PLANEPTR pl = scratch.Planes[i];
                if (!pl || pl == (PLANEPTR)-1 || !m68k_in_mem(ctx, host_to_m68k(ctx, pl), plane_size))
                    return 0;
            }
        }
        ret = AllocSpriteDataA(bm, mtags ? tags : NULL);
    }
    return m68k_native_out(ctx, (APTR)ret);
}

/* -492: AllocRaster(D0=width, D1=height) -> D0=plane. The program writes
   the plane itself and names it in a BitMap, so it is chip memory of its
   own, of the size native AllocRaster() asks AllocMem() for. Like there,
   the plane is not cleared. */
static IPTR thunk_gfx_AllocRaster_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG size = RASSIZE(THUNK_D(0), THUNK_D(1));

    return size ? M68KEmu_HeapAlloc(ctx, size, MEMF_CHIP) : 0;
}

/* -498: FreeRaster(A0=plane, D0=width, D1=height): a FreeMem() of the same
   size, as in native code, so a plane from AllocMem() may come here too. */
static IPTR thunk_gfx_FreeRaster_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG plane = THUNK_A(0);

    if (plane)
        M68KEmu_HeapFree(ctx, plane, RASSIZE(THUNK_D(0), THUNK_D(1)));
    return 0;
}

/* ── calls whose arguments point at small structures or arrays in the
   program's memory, which native code would read or write in host order ── */

/* intuition -84: CurrentTime(A0=seconds, A1=micros) */
static IPTR thunk_intuition_CurrentTime_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG secs = 0, micros = 0;

    CurrentTime(&secs, &micros);
    if (THUNK_A(0)) m68k_write32(ctx, THUNK_A(0), secs);
    if (THUNK_A(1)) m68k_write32(ctx, THUNK_A(1), micros);
    return 0;
}

/* intuition -618: DrawImageState(A0=rp, A1=image, D0=left, D1=top, D2=state, A2=drawinfo) */
static IPTR thunk_intuition_DrawImageState_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(0));
    struct DrawInfo *dri = THUNK_A(2) ? (struct DrawInfo *)shadow_lookup(ctx, THUNK_A(2)) : NULL;
    struct Image *im;

    if (!rp || !THUNK_A(1))
        return 0;
    if ((im = shadow_lookup(ctx, THUNK_A(1))))
        DrawImageState(rp, im, (LONG)THUNK_D(0), (LONG)THUNK_D(1), THUNK_D(2), dri);
    else if ((im = image_from_m68k(ctx, THUNK_A(1), 64)))
    {
        DrawImageState(rp, im, (LONG)THUNK_D(0), (LONG)THUNK_D(1), THUNK_D(2), dri);
        image_free(im);
    }
    return 0;
}

/* intuition -474: QueryOverscan(A0=displayID, A1=rect, D0=oScanType) */
static IPTR thunk_intuition_QueryOverscan_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Rectangle r;
    LONG ok;

    memset(&r, 0, sizeof(r));
    ok = QueryOverscan(THUNK_A(0), &r, (WORD)THUNK_D(0));
    if (ok && THUNK_A(1))
    {
        m68k_write16(ctx, THUNK_A(1),     r.MinX);
        m68k_write16(ctx, THUNK_A(1) + 2, r.MinY);
        m68k_write16(ctx, THUNK_A(1) + 4, r.MaxX);
        m68k_write16(ctx, THUNK_A(1) + 6, r.MaxY);
    }
    return ok;
}

/* dos -816: StrToLong(D1=string, D2=value) */
static IPTR thunk_dos_StrToLong_m(struct M68KEmuContext *ctx, void *cpu)
{
    CONST_STRPTR str = (CONST_STRPTR)m68k_to_host(ctx, THUNK_D(1));
    LONG v = 0, n;

    if (!str)
        return (IPTR)-1;
    n = StrToLong(str, &v);
    if (n >= 0 && THUNK_D(2))
        m68k_write32(ctx, THUNK_D(2), v);
    return (IPTR)n;
}

/* utility: struct ClockData is seven words, sec min hour mday month year wday */
static void clockdata_in(struct M68KEmuContext *ctx, ULONG m, struct ClockData *cd)
{
    cd->sec   = m68k_read16(ctx, m);
    cd->min   = m68k_read16(ctx, m + 2);
    cd->hour  = m68k_read16(ctx, m + 4);
    cd->mday  = m68k_read16(ctx, m + 6);
    cd->month = m68k_read16(ctx, m + 8);
    cd->year  = m68k_read16(ctx, m + 10);
    cd->wday  = m68k_read16(ctx, m + 12);
}

/* utility -120: Amiga2Date(D0=seconds, A0=result) */
static IPTR thunk_utility_Amiga2Date_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ClockData cd;
    ULONG m = THUNK_A(0);

    if (!m)
        return 0;
    Amiga2Date(THUNK_D(0), &cd);
    m68k_write16(ctx, m,      cd.sec);
    m68k_write16(ctx, m + 2,  cd.min);
    m68k_write16(ctx, m + 4,  cd.hour);
    m68k_write16(ctx, m + 6,  cd.mday);
    m68k_write16(ctx, m + 8,  cd.month);
    m68k_write16(ctx, m + 10, cd.year);
    m68k_write16(ctx, m + 12, cd.wday);
    return 0;
}

/* utility -126: Date2Amiga(A0=date) / -132: CheckDate(A0=date) */
static IPTR thunk_utility_Date2Amiga_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ClockData cd;

    if (!THUNK_A(0))
        return 0;
    clockdata_in(ctx, THUNK_A(0), &cd);
    return Date2Amiga(&cd);
}

static IPTR thunk_utility_CheckDate_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ClockData cd;

    if (!THUNK_A(0))
        return 0;
    clockdata_in(ctx, THUNK_A(0), &cd);
    return CheckDate(&cd);
}

/* graphics -336: PolyDraw(A1=rp, D0=count, A0=array of x,y words) */
static IPTR thunk_gfx_PolyDraw_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    LONG n = (WORD)THUNK_D(0), i;
    ULONG a = THUNK_A(0);
    WORD *xy;

    if (!rp || !a || n <= 0 || !(xy = AllocMem(n * 4, MEMF_ANY)))
        return 0;
    for (i = 0; i < n * 2; i++)
        xy[i] = (WORD)m68k_read16(ctx, a + i * 2);
    PolyDraw(rp, n, xy);
    FreeMem(xy, n * 4);
    rp_state_out(ctx, THUNK_A(1), rp, FALSE);
    return 0;
}

/* graphics -510/-504/-522/-558: Or/And/Clear/XorRectRegion(A0=region, A1=rect) */
static BOOL rect_in(struct M68KEmuContext *ctx, ULONG m, struct Rectangle *r)
{
    if (!m)
        return FALSE;
    r->MinX = (WORD)m68k_read16(ctx, m);
    r->MinY = (WORD)m68k_read16(ctx, m + 2);
    r->MaxX = (WORD)m68k_read16(ctx, m + 4);
    r->MaxY = (WORD)m68k_read16(ctx, m + 6);
    return TRUE;
}

#define RECT_REGION_THUNK(name) \
static IPTR thunk_gfx_##name##_m(struct M68KEmuContext *ctx, void *cpu) \
{ \
    struct Region *rg = (struct Region *)m68k_to_host_or_shadow(ctx, THUNK_A(0)); \
    struct Rectangle r; \
    if (!rg || !rect_in(ctx, THUNK_A(1), &r)) \
        return 0; \
    return (IPTR)name(rg, &r); \
}
RECT_REGION_THUNK(OrRectRegion)
RECT_REGION_THUNK(XorRectRegion)
RECT_REGION_THUNK(ClearRectRegion)

static IPTR thunk_gfx_AndRectRegion_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Region *rg = (struct Region *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    struct Rectangle r;

    if (rg && rect_in(ctx, THUNK_A(1), &r))
        AndRectRegion(rg, &r);
    return 0;
}

/* exec -222: AllocEntry(A0=memList): a copy of the list with each entry
   allocated, or the failing requirements with bit 31 set.
   MemList: Node (14), ml_NumEntries (word), then {reqs/addr, length} pairs */
static IPTR thunk_exec_AllocEntry_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG ml = THUNK_A(0), n, i, copy, size;

    if (!ml)
        return 0x80000000;
    n = m68k_read16(ctx, ml + 14);
    size = 16 + n * 8;
    if (!m68k_in_mem(ctx, ml, size))
        return 0x80000000;
    if (!(copy = M68KEmu_HeapAlloc(ctx, size, MEMF_CLEAR)))
        return 0x80000000 | MEMF_PUBLIC;
    memcpy(ctx->mem + copy, ctx->mem + ml, size);
    for (i = 0; i < n; i++)
    {
        ULONG e = copy + 16 + i * 8, reqs = m68k_read32(ctx, e), len = m68k_read32(ctx, e + 4);
        ULONG a = len ? M68KEmu_HeapAlloc(ctx, len, reqs) : 0;

        if (len && !a)
        {
            while (i-- > 0)
                M68KEmu_HeapFree(ctx, m68k_read32(ctx, copy + 16 + i * 8), 0);
            M68KEmu_HeapFree(ctx, copy, size);
            return 0x80000000 | reqs;
        }
        m68k_write32(ctx, e, a);
    }
    return copy;
}

/* exec -228: FreeEntry(A0=memList) */
static IPTR thunk_exec_FreeEntry_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG ml = THUNK_A(0), n, i;

    if (!ml)
        return 0;
    n = m68k_read16(ctx, ml + 14);
    for (i = 0; i < n; i++)
        M68KEmu_HeapFree(ctx, m68k_read32(ctx, ml + 16 + i * 8), 0);
    M68KEmu_HeapFree(ctx, ml, 0);
    return 0;
}

/* icon -96: FindToolType(A0=toolTypeArray, A1=typeName): an array of 68k
   string pointers. The whole name before '=' must match, blanks around
   '=' allowed (V44); the result points into the program's string. */
IPTR thunk_icon_FindToolType_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG tt = THUNK_A(0), name = THUNK_A(1), s;
    ULONG namelen;

    if (!tt || !name || name >= ctx->mem_size)
        return 0;
    namelen = strnlen((const char *)ctx->mem + name, ctx->mem_size - name);
    for (; m68k_in_mem(ctx, tt, 4) && (s = m68k_read32(ctx, tt)); tt += 4)
    {
        const char *e, *p;
        ULONG len;

        if (s >= ctx->mem_size)
            break;
        e = (const char *)ctx->mem + s;
        for (len = 0; len < ctx->mem_size - s && e[len] && e[len] != '='; len++)
            ;
        while (len > 0 && e[len - 1] == ' ')
            len--;
        if (len != namelen || Strnicmp((CONST_STRPTR)e, (CONST_STRPTR)ctx->mem + name, len))
            continue;
        p = e + len;
        while (*p == ' ')
            p++;
        if (*p == '=')
            for (p++; *p == ' '; p++)
                ;
        return s + (ULONG)(p - e);
    }
    return 0;
}


const struct M68KThunkEntry m68kemu_thunks_utility_manual[] = {
    { 30, m68k_utility_FindTagItem },
    { 36, m68k_utility_GetTagData },
    { 42, m68k_utility_PackBoolTags },
    { 48, m68k_utility_NextTagItem },
    { 54, m68k_utility_FilterTagChanges },
    { 60, m68k_utility_MapTags },
    { 66, m68k_utility_AllocateTagItems },
    { 72, m68k_utility_CloneTagItems },
    { 78, m68k_utility_FreeTagItems },
    { 84, m68k_utility_RefreshTagItemClones },
    { 90, m68k_utility_TagInArray },
    { 96, m68k_utility_FilterTagItems },
    { 102, m68k_utility_CallHookPkt },
    { 150, m68k_utility_SDivMod32 },
    { 156, m68k_utility_UDivMod32 },
    { 198, m68k_utility_SMult64 },
    { 204, m68k_utility_UMult64 },
    { 120, thunk_utility_Amiga2Date_m },
    { 126, thunk_utility_Date2Amiga_m },
    { 132, thunk_utility_CheckDate_m },
};
const ULONG m68kemu_thunks_utility_manual_count = sizeof(m68kemu_thunks_utility_manual) / sizeof(m68kemu_thunks_utility_manual[0]);

/* -900: GetRGB32(A0=cm, D0=first, D1=ncolors, A1=table): the table is m68k longs */
static IPTR thunk_gfx_GetRGB32(struct M68KEmuContext *ctx, void *cpu)
{
    struct ColorMap *cm = (struct ColorMap *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    ULONG first = THUNK_D(0), n = THUNK_D(1), table = THUNK_A(1);
    ULONG *rgb;

    if (!cm || !table || !n) return 0;
    if (n > 256) n = 256;
    if (!(rgb = AllocMem(n * 12, MEMF_CLEAR))) return 0;
    GetRGB32(cm, first, n, rgb);
    for (ULONG i = 0; i < n * 3; i++)
        m68k_write32(ctx, table + i * 4, rgb[i]);
    FreeMem(rgb, n * 12);
    return 0;
}

/* -882: LoadRGB32(A0=vp, A1=table): runs of (count << 16 | first) and count
   r,g,b longs, ended by a zero count */
static IPTR thunk_gfx_LoadRGB32(struct M68KEmuContext *ctx, void *cpu)
{
    struct ViewPort *vp = (struct ViewPort *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    ULONG table = THUNK_A(1), p = table, words = 0, count, *native;

    if (!vp || !table) return 0;
    do
    {
        count = m68k_read32(ctx, p) >> 16;
        words += 1 + count * 3;
        p += (1 + count * 3) * 4;
        if (words > 256 * 3 + 64) return 0;      /* not a colour table */
    } while (count);
    if (!(native = AllocMem(words * 4, MEMF_ANY))) return 0;
    for (ULONG i = 0; i < words; i++)
        native[i] = m68k_read32(ctx, table + i * 4);
    LoadRGB32(vp, native);
    FreeMem(native, words * 4);
    return 0;
}

extern ULONG m68k_font_name(struct M68KEmuContext *ctx, struct TextFont *tf);

/* an m68k TextAttr: ta_Name(4) ta_YSize(2) ta_Style(1) ta_Flags(1).
   Validates the full 8-byte span and a non-empty NUL-terminated ta_Name
   inside containment, and strips FSF_TAGGED for plain struct TextAttr callers
   so native font routines never read tta_Tags past a 16-byte stack TextAttr. */
static BOOL textattr_in(struct M68KEmuContext *ctx, ULONG m68k_ta, struct TextAttr *ta)
{
    ULONG name;
    if (!m68k_in_mem(ctx, m68k_ta, 8)) return FALSE;
    name = m68k_read32(ctx, m68k_ta + M68K_TA_NAME);
    if (!name || name >= ctx->mem_size || !ctx->mem[name] ||
        !memchr(ctx->mem + name, 0, ctx->mem_size - name))
        return FALSE;
    ta->ta_Name  = (STRPTR)(ctx->mem + name);
    ta->ta_YSize = m68k_read16(ctx, m68k_ta + M68K_TA_YSIZE);
    ta->ta_Style = ctx->mem[m68k_ta + M68K_TA_STYLE] & (UBYTE)~FSF_TAGGED;
    ta->ta_Flags = ctx->mem[m68k_ta + M68K_TA_FLAGS];
    return TRUE;
}

/* an m68k TextAttr or TTextAttr (+8 tta_Tags when FSF_TAGGED is set).
   Strictly accepts only TA_DeviceDPI (packed numeric (XDPI<<16)|YDPI) in
   caller-owned tags[2] because unknown TAG_USER data may be guest pointers
   (e.g. OT_Indirect tags). Handles TAG_IGNORE/TAG_SKIP/TAG_MORE/TAG_DONE,
   rejects malformed, OOB, cyclic, or unsupported tag lists, and strips
   FSF_TAGGED when an 8-byte TextAttr inherited it without a valid tag list. */
static BOOL ttextattr_in(struct M68KEmuContext *ctx, ULONG m68k_ta,
                         struct TTextAttr *tta, struct TagItem tags[2])
{
    memset(tta, 0, sizeof(*tta));
    if (!textattr_in(ctx, m68k_ta, (struct TextAttr *)tta))
        return FALSE;
    if ((ctx->mem[m68k_ta + M68K_TA_STYLE] & FSF_TAGGED) && m68k_in_mem(ctx, m68k_ta, 12))
    {
        ULONG p = m68k_read32(ctx, m68k_ta + 8);
        if (p && m68k_in_mem(ctx, p, 8) && tags)
        {
            int guard = 0;
            BOOL valid = FALSE, has_dpi = FALSE;
            ULONG dpi = 0;
            while (guard++ < 256)
            {
                ULONG tag, val;
                if (!m68k_in_mem(ctx, p, 8))
                    break;
                tag = m68k_read32(ctx, p);
                val = m68k_read32(ctx, p + 4);
                if (tag == TAG_DONE) { valid = TRUE; break; }
                if (tag == TAG_IGNORE)
                {
                    if (8 > ctx->mem_size - p) break;
                    p += 8;
                    continue;
                }
                if (tag == TAG_MORE)
                {
                    if (!val) { valid = TRUE; break; }
                    p = val;
                    continue;
                }
                if (tag == TAG_SKIP)
                {
                    if (val > 0x100000UL || 8 * (val + 1) > ctx->mem_size - p) break;
                    p += 8 * (val + 1);
                    continue;
                }
                if (tag != TA_DeviceDPI)
                    break;
                if (!has_dpi)
                {
                    dpi = val;
                    has_dpi = TRUE;
                }
                if (8 > ctx->mem_size - p) break;
                p += 8;
            }
            if (valid && has_dpi)
            {
                tags[0].ti_Tag = TA_DeviceDPI;
                tags[0].ti_Data = (IPTR)dpi;
                tags[1].ti_Tag = TAG_DONE;
                tags[1].ti_Data = 0;
                tta->tta_Style |= FSF_TAGGED;
                tta->tta_Tags = tags;
            }
        }
    }
    return TRUE;
}

/* struct TextExtent in 68k order: te_Width, te_Height, te_Extent MinX/MinY/MaxX/MaxY */
static void textextent_out(struct M68KEmuContext *ctx, ULONG m, struct TextExtent *te)
{
    if (!m68k_in_mem(ctx, m, 12))
        return;
    m68k_write16(ctx, m, (UWORD)te->te_Width);
    m68k_write16(ctx, m + 2, (UWORD)te->te_Height);
    m68k_write16(ctx, m + 4, (UWORD)te->te_Extent.MinX);
    m68k_write16(ctx, m + 6, (UWORD)te->te_Extent.MinY);
    m68k_write16(ctx, m + 8, (UWORD)te->te_Extent.MaxX);
    m68k_write16(ctx, m + 10, (UWORD)te->te_Extent.MaxY);
}

static void textextent_in(struct M68KEmuContext *ctx, ULONG m, struct TextExtent *te)
{
    te->te_Width = (WORD)m68k_read16(ctx, m);
    te->te_Height = (WORD)m68k_read16(ctx, m + 2);
    te->te_Extent.MinX = (WORD)m68k_read16(ctx, m + 4);
    te->te_Extent.MinY = (WORD)m68k_read16(ctx, m + 6);
    te->te_Extent.MaxX = (WORD)m68k_read16(ctx, m + 8);
    te->te_Extent.MaxY = (WORD)m68k_read16(ctx, m + 10);
}

/* graphics -690: TextExtent(A1=rp, A0=string, D0=count, A2=textExtent) */
static IPTR thunk_gfx_TextExtent_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    struct TextExtent te;

    if (!rp || !THUNK_A(0))
        return 0;
    memset(&te, 0, sizeof(te));
    TextExtent(rp, (CONST_STRPTR)m68k_to_host(ctx, THUNK_A(0)), THUNK_D(0), &te);
    textextent_out(ctx, THUNK_A(2), &te);
    return 0;
}

/* graphics -696: TextFit(A1=rp, A0=string, D0=strLen, A2=textExtent,
   A3=constrainingExtent, D1=strDirection, D2=bitWidth, D3=bitHeight) */
static IPTR thunk_gfx_TextFit_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    struct TextExtent te, ce;
    ULONG r;

    if (!rp || !THUNK_A(0))
        return 0;
    memset(&te, 0, sizeof(te));
    if (THUNK_A(3))
        textextent_in(ctx, THUNK_A(3), &ce);
    r = TextFit(rp, (CONST_STRPTR)m68k_to_host(ctx, THUNK_A(0)), THUNK_D(0), &te,
                THUNK_A(3) ? &ce : NULL, (LONG)THUNK_D(1), THUNK_D(2), THUNK_D(3));
    textextent_out(ctx, THUNK_A(2), &te);
    return r;
}

/* graphics -762: FontExtent(A0=font, A1=fontExtent). Only a font the program
   opened has a native TextFont: one it built in its own memory is not given to
   native code, which follows the pointers to the glyph tables. */
static IPTR thunk_gfx_FontExtent_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct TextFont *font = shadow_lookup(ctx, THUNK_A(0));
    struct TextExtent te;

    if (font && m68k_in_mem(ctx, THUNK_A(1), 12))
    {
        FontExtent(font, &te);
        textextent_out(ctx, THUNK_A(1), &te);
    }
    return 0;
}

/* graphics -474: AskFont(A1=rp, A0=textAttr): the name as a 68k string */
static IPTR thunk_gfx_AskFont(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = resolve_rp(ctx, THUNK_A(1));
    struct TextFont *tf = rp && rp->Font ? rp->Font : GfxBase->DefaultFont;
    ULONG ta = THUNK_A(0);

    if (!tf || !m68k_in_mem(ctx, ta, 8))
        return 0;
    m68k_write32(ctx, ta, m68k_font_name(ctx, tf));
    m68k_write16(ctx, ta + 4, tf->tf_YSize);
    ctx->mem[ta + 6] = tf->tf_Style;
    ctx->mem[ta + 7] = tf->tf_Flags;
    return 0;
}

/* graphics -72: OpenFont(A0=textAttr) -> D0=font */
static IPTR thunk_gfx_OpenFont(struct M68KEmuContext *ctx, void *cpu)
{
    struct TTextAttr tta;
    struct TagItem tags[2];
    struct TextFont *font;
    ULONG mfont;
    if (!ttextattr_in(ctx, THUNK_A(0), &tta, tags)) return 0;
    font = OpenFont((struct TextAttr *)&tta);
    if (!font) return 0;
    /* programs read tf_YSize, tf_Baseline... from the font */
    mfont = shadow_create_by_name(ctx, "TextFont", font);
    if (!mfont)
        CloseFont(font);
    return (IPTR)mfont;
}

/* The weight comes from the size, style and flags of the two attributes.
   Native WeighTAMatch() reads neither the name nor the tags, so neither is
   taken from program memory. */
static BOOL weigh_attr_in(struct M68KEmuContext *ctx, ULONG m, struct TTextAttr *ta)
{
    if (!m68k_in_mem(ctx, m, M68K_SIZEOF_TEXTATTR))
        return FALSE;
    ta->tta_Name  = NULL;
    ta->tta_YSize = m68k_read16(ctx, m + M68K_TA_YSIZE);
    ta->tta_Style = ctx->mem[m + M68K_TA_STYLE];
    ta->tta_Flags = ctx->mem[m + M68K_TA_FLAGS];
    ta->tta_Tags  = NULL;
    return TRUE;
}

/* graphics -804: WeighTAMatch(A0=requested, A1=target, A2=targetTags) */
static IPTR thunk_gfx_WeighTAMatch(struct M68KEmuContext *ctx, void *cpu)
{
    struct TTextAttr requested, target;

    if (!weigh_attr_in(ctx, THUNK_A(0), &requested) || !weigh_attr_in(ctx, THUNK_A(1), &target))
        return 0;
    return (IPTR)WeighTAMatch((struct TextAttr *)&requested, (struct TextAttr *)&target, NULL);
}

/* diskfont -30: OpenDiskFont(A0=textAttr) -> D0=font */
static IPTR thunk_diskfont_OpenDiskFont_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct TTextAttr tta;
    struct TagItem tags[2];
    struct TextFont *font;
    ULONG mfont;
    if (!ttextattr_in(ctx, THUNK_A(0), &tta, tags)) return 0;
    font = OpenDiskFont((struct TextAttr *)&tta);
    if (!font) return 0;
    mfont = shadow_create_by_name(ctx, "TextFont", font);
    if (!mfont)
        CloseFont(font);
    return (IPTR)mfont;
}

/* Write the name and the embedded tags of one TFontContents entry at
   'addr'. Native keeps the tags as native TagItems that end where
   tfc_TagCount ends, each value a big-endian long read from the font file;
   a 68k entry has 8-byte items in the same place. All value tags up to
   TAG_DONE are copied, skipping control tags and OT_Indirect tags.
   Returns FALSE when the tag count does not fit in the entry: native has
   then written its tags over the name, so the name is lost and the copy
   gets an empty name and no tags. */
static BOOL fontcontents_tags_out(struct M68KEmuContext *ctx, ULONG addr, const struct FontContents *entry)
{
    const struct TFontContents *tfc = (const struct TFontContents *)entry;
    const UBYTE *src = (const UBYTE *)entry;
    ULONG end = sizeof(entry->fc_FileName), name_bytes = sizeof(tfc->tfc_FileName);
    ULONG n = tfc->tfc_TagCount, i, out_count = 0;
    ULONG out_tags[MAXFONTPATH / 8], out_data[MAXFONTPATH / 8];
    BOOL tags = FALSE;

    if ((entry->fc_Style & FSF_TAGGED) && n > end / sizeof(struct TagItem))
    {
        m68k_write16(ctx, addr + 254, 0);
        return FALSE;
    }
    if ((entry->fc_Style & FSF_TAGGED) && n)
    {
        ULONG limit = n - 1;

        if (limit > (end / 8) - 1)
            limit = (end / 8) - 1;
        tags = TRUE;
        name_bytes = end - n * sizeof(struct TagItem);
        for (i = 0; i < n; i++)
        {
            struct TagItem item;
            ULONG tag;

            memcpy(&item, src + name_bytes + i * sizeof(item), sizeof(item));
            if (item.ti_Tag == TAG_DONE)
                break;
            tag = AROS_BE2LONG((ULONG)item.ti_Tag);
            if (tag == TAG_IGNORE || tag == TAG_MORE || tag == TAG_SKIP || (tag & OT_Indirect))
                continue;
            if (out_count < limit)
            {
                out_tags[out_count] = tag;
                out_data[out_count] = AROS_BE2LONG((ULONG)item.ti_Data);
                out_count++;
            }
        }
    }

    /* the block is cleared, so the name stays terminated */
    if (name_bytes > 1)
        memcpy(ctx->mem + addr, src, name_bytes - 1);
    if (tags)
    {
        ULONG total_tags = out_count + 1;
        ULONG tag_addr = addr + end - total_tags * 8;

        for (i = 0; i < out_count; i++, tag_addr += 8)
        {
            m68k_write32(ctx, tag_addr, out_tags[i]);
            m68k_write32(ctx, tag_addr + 4, out_data[i]);
        }
        /* the data of TAG_DONE lies over the count and is not written */
        m68k_write32(ctx, tag_addr, TAG_DONE);
        m68k_write16(ctx, addr + 254, (UWORD)total_tags);
    }
    else
        m68k_write16(ctx, addr + 254, 0);
    return TRUE;
}

/* diskfont -42: NewFontContents(A0=fontsLock, A1=fontName) -> D0=header.
   A program reads the block and may write it to a file, so it gets a copy
   in its own memory: a header of two words and entries of 260 bytes, the
   same sizes as native, with the words big-endian. */
static IPTR thunk_diskfont_NewFontContents_m(struct M68KEmuContext *ctx, void *cpu)
{
    BPTR lock = m68k_bptr_in(ctx, THUNK_A(0));
    ULONG mname = THUNK_A(1);
    const char *name = (const char *)m68k_to_host(ctx, mname);
    ULONG max_len, len, slot, addr;
    struct FontContentsHeader *native;

    if (!name)
        return 0;
    max_len = ctx->mem_size - mname;
    if (max_len > MAXFONTNAME)
        max_len = MAXFONTNAME;
    for (len = 0; len < max_len && name[len] != '\0'; len++)
        ;
    if (len == max_len)
        return 0;

    for (slot = 0; slot < M68KEMU_MAX_FONTCONTENTS && ctx->font_contents[slot]; slot++)
        ;
    if (slot == M68KEMU_MAX_FONTCONTENTS)
    {
        m68k_log(ctx, "%s: NewFontContents: too many live copies",
                 ctx->program_name[0] ? ctx->program_name : "68k program");
        return 0;
    }

    native = NewFontContents(lock, (STRPTR)name);
    if (!native)
        return 0;

    addr = M68KEmu_HeapAlloc(ctx, 4 + native->fch_NumEntries * 260, MEMF_PUBLIC | MEMF_CLEAR);
    if (addr)
    {
        const struct FontContents *entry = (const struct FontContents *)(native + 1);
        BOOL tagged = native->fch_FileID == TFCH_ID || native->fch_FileID == OFCH_ID;
        ULONG out = addr + 4;
        UWORD i;

        m68k_write16(ctx, addr, native->fch_FileID);
        m68k_write16(ctx, addr + 2, native->fch_NumEntries);
        for (i = 0; i < native->fch_NumEntries; i++, entry++, out += 260)
        {
            UBYTE style = entry->fc_Style;

            /* a tag count too large for the entry leaves the copy untagged
               and without a name */
            if (tagged && !fontcontents_tags_out(ctx, out, entry))
                style &= ~FSF_TAGGED;
            else if (!tagged)
                memcpy(ctx->mem + out, entry->fc_FileName, sizeof(entry->fc_FileName));
            m68k_write16(ctx, out + 256, entry->fc_YSize);
            ctx->mem[out + 258] = style;
            ctx->mem[out + 259] = entry->fc_Flags;
        }
        ctx->font_contents[slot] = addr;
    }
    DisposeFontContents(native);
    return addr;
}

/* diskfont -48: DisposeFontContents(A1=header): free only a copy NewFontContents made */
static IPTR thunk_diskfont_DisposeFontContents_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = THUNK_A(1);

    if (!addr)
        return 0;
    for (ULONG i = 0; i < M68KEMU_MAX_FONTCONTENTS; i++)
    {
        if (ctx->font_contents[i] == addr)
        {
            ctx->font_contents[i] = 0;
            M68KEmu_HeapFree(ctx, addr, 0);
            return 0;
        }
    }
    m68k_log(ctx, "%s: DisposeFontContents(%08lx): not a bridge copy, ignored",
             ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)addr);
    return 0;
}

/* ── character hooks: native code formats, the program's hook gets the
   characters. The native call collects them; a small 68k routine run after
   the thunk (tail_pc) calls the 68k hook once per character, the closing NUL
   included, with A0 = hook, A2 = object, A1 = character, then returns the
   call's result in D0. ── */
#define PCH_DATA    0x60            /* hook, object, result */
#define PCH_BUF     0x70
#define PCH_BUFLEN  2048

struct pch_collect
{
    char  *buf;
    ULONG  len;
};

AROS_UFH3(static void, pch_collect_func,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(APTR, obj, A2),
    AROS_UFHA(ULONG, ch, A1))
{
    AROS_USERFUNC_INIT
    struct pch_collect *c = (struct pch_collect *)h->h_Data;

    if (c->len < PCH_BUFLEN - 1 && (c->len == 0 || c->buf[c->len - 1] || (UBYTE)ch))
        c->buf[c->len++] = (char)ch;
    AROS_USERFUNC_EXIT
}

static ULONG pch_stub(struct M68KEmuContext *ctx)
{
    static const UWORD code[] =
    {
        0x48E7, 0x2030,                 /* movem.l d2/a2-a3,-(sp)   */
        0x267C, 0x0000, 0x0000,         /* movea.l #buf,a3          */
        0x7000,                         /* loop: moveq #0,d0        */
        0x101B,                         /* move.b (a3)+,d0          */
        0x2400,                         /* move.l d0,d2             */
        0x2240,                         /* movea.l d0,a1            */
        0x2079, 0x0000, 0x0000,         /* movea.l hook,a0          */
        0x2479, 0x0000, 0x0000,         /* movea.l object,a2        */
        0x487A, 0x0008,                 /* pea ret(pc)              */
        0x2F28, 0x0008,                 /* move.l h_Entry(a0),-(sp) */
        0x4E75,                         /* rts: call the hook       */
        0x4A82,                         /* ret: tst.l d2            */
        0x66DE,                         /* bne.b loop               */
        0x2039, 0x0000, 0x0000,         /* move.l result,d0         */
        0x4CDF, 0x0C04,                 /* movem.l (sp)+,d2/a2-a3   */
        0x4E75                          /* rts                      */
    };
    ULONG s = ctx->pch_stub, i;

    if (s)
        return s;
    if (!(s = M68KEmu_HeapAlloc(ctx, PCH_BUF + PCH_BUFLEN, MEMF_CLEAR)))
        return 0;
    for (i = 0; i < sizeof(code) / sizeof(code[0]); i++)
        m68k_write16(ctx, s + i * 2, code[i]);
    m68k_write32(ctx, s + 6, s + PCH_BUF);
    m68k_write32(ctx, s + 20, s + PCH_DATA);
    m68k_write32(ctx, s + 26, s + PCH_DATA + 4);
    m68k_write32(ctx, s + 46, s + PCH_DATA + 8);
    m68k_engine_invalidate(ctx);
    ctx->pch_stub = s;
    return s;
}

/* after the thunk, feed the collected characters to the 68k hook */
static void pch_emit(struct M68KEmuContext *ctx, ULONG hook, ULONG object,
                     struct pch_collect *c, ULONG result)
{
    ULONG s = pch_stub(ctx);
    struct M68KTaskState *ts;

    if (!s || !hook)
        return;
    if (!c->len || c->buf[c->len - 1])
        c->buf[c->len++] = 0;
    memcpy(ctx->mem + s + PCH_BUF, c->buf, c->len);
    m68k_write32(ctx, s + PCH_DATA, hook);
    m68k_write32(ctx, s + PCH_DATA + 4, object);
    m68k_write32(ctx, s + PCH_DATA + 8, result);
    ts = m68k_ts(ctx);
    ts->tail_pc = s;
    ts->tail_d0 = result;
    ts->tail_a0 = hook;
    ts->tail_a6 = ctx->m68k_sysbase;
}

/* locale -60: FormatDate(A0=locale, A1=template, A2=date, A3=hook) */
static IPTR thunk_locale_FormatDate_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Locale *loc = (struct Locale *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    CONST_STRPTR tmpl = (CONST_STRPTR)m68k_to_host(ctx, THUNK_A(1));
    ULONG md = THUNK_A(2);
    struct DateStamp ds;
    char buf[PCH_BUFLEN];
    struct pch_collect c = { buf, 0 };
    struct Hook h;
    struct Locale *own = NULL;

    if (!tmpl || !md || !THUNK_A(3))
        return 0;
    ds.ds_Days   = (LONG)m68k_read32(ctx, md);
    ds.ds_Minute = (LONG)m68k_read32(ctx, md + 4);
    ds.ds_Tick   = (LONG)m68k_read32(ctx, md + 8);
    if (!loc)
        loc = own = OpenLocale(NULL);
    if (!loc)
        return 0;
    memset(&h, 0, sizeof(h));
    h.h_Entry = (HOOKFUNC)pch_collect_func;
    h.h_Data  = &c;
    FormatDate(loc, tmpl, &ds, &h);
    if (own)
        CloseLocale(own);
    pch_emit(ctx, THUNK_A(3), THUNK_A(0), &c, 0);
    return 0;
}

/* One argument position of a locale FormatString() template: its size in the
   program's data stream, its size in the native one, and its kind. */
#define FS_MAXPOS 32
#define FS_UNSIGNED 0
#define FS_SIGNED   1
#define FS_STRING   2
#define FS_POINTER  3
struct fs_arg { UBYTE size68, sizen, kind; };

/* Read a template as locale.library reads it, InternalFormatString() for the
   grammar and GetDataStreamFromFormat() for the native stream:
   %[n$][-][0][width][.limit][i|l|ll]type. A position takes 2 bytes in the
   program's stream (a WORD), 4 with l, 8 with ll, 4 with i (its IPTR) and 4
   for s, p and P; natively 2, 4, 8, an IPTR and an IPTR. Fills args[] by
   position and returns the highest position, 0 when the template takes
   none, or -1 for a template this bridge does not convert: %b (a BSTR), %L
   (its native stream and its read size disagree), a length on s, p or P, a
   type locale does not know or a % at the end, a position 0 or above FS_MAXPOS,
   explicit positions mixed with implicit ones, a position used with two sizes, a gap between positions,
   or more than FS_MAXPOS. */
static int fs_template(const char *t, struct fs_arg *args)
{
    BOOL counted = FALSE, numbered = FALSE, seen[FS_MAXPOS + 1] = { FALSE };
    int max = 0, next = 0;

    for (; *t; t++)
    {
        struct fs_arg a;
        const char *d;
        int pos = 0, n = 0, len = 0;

        if (*t != '%')
            continue;
        if (t[1] == '%')
        {
            t++;
            continue;
        }
        t++;
        for (d = t; *d >= '0' && *d <= '9'; d++)
            if (n <= FS_MAXPOS)
                n = n * 10 + (*d - '0');
        if (d != t && *d == '$')
        {
            if (n < 1 || n > FS_MAXPOS)
                return -1;              /* %0$: locale would read in front of its index stream */
            pos = n;
            t = d + 1;
        }
        if (*t == '-')
            t++;
        while (*t >= '0' && *t <= '9')
            t++;                        /* fill and width */
        if (*t == '.')
            for (t++; *t >= '0' && *t <= '9'; t++)
                ;
        if (*t == 'i')
        {
            len = 'i';
            t++;
        }
        else if (*t == 'l')
        {
            len = 4;
            if (*++t == 'l')
            {
                len = 8;
                t++;
            }
        }
        switch (*t)
        {
        case 'd': case 'D': case 'c': case 'u': case 'U': case 'x': case 'X':
            a.kind = (*t == 'd' || *t == 'D') ? FS_SIGNED : FS_UNSIGNED;
            a.size68 = len == 'i' ? 4 : len ? len : 2;
            a.sizen = len == 'i' ? (int)sizeof(IPTR) : len ? len : 2;
            break;
        case 's': case 'p': case 'P':
            if (len)
                return -1;
            a.kind = *t == 's' ? FS_STRING : FS_POINTER;
            a.size68 = 4;
            a.sizen = sizeof(IPTR);
            break;
        default:                        /* %b, %L, an unknown type, or the end of the template */
            return -1;
        }
        if (pos)
            numbered = TRUE;
        else
        {
            counted = TRUE;
            pos = ++next;
        }
        if ((numbered && counted) || pos < 1 || pos > FS_MAXPOS)
            return -1;
        if (seen[pos] && (args[pos].size68 != a.size68 || args[pos].sizen != a.sizen || args[pos].kind != a.kind))
            return -1;
        args[pos] = a;
        seen[pos] = TRUE;
        if (pos > max)
            max = pos;
    }
    for (int p = 1; p <= max; p++)
        if (!seen[p])
            return -1;
    return max;
}

/* locale -66: FormatString(A0=locale, A1=fmtTemplate, A2=dataStream, A3=putCharFunc) -> D0=next data.
   The native call calls putCharFunc for every character, and the program's
   hook is 68k code. As for FormatDate, the native call fills a buffer and
   the program's hook gets the characters after the thunk. The arguments are
   laid out by position, as locale does it, in the program's stream and in a
   native one: integers widened as their size says, a string as the address of
   the program's own text, NULL when it does not lie in the program's memory,
   a pointer as the program's value. The result is the program's stream
   behind its highest position. A template or a stream that does not lie in
   the program's memory is not read, and a template fs_template() does not
   convert is not formatted, with a line in the log. */
static IPTR thunk_locale_FormatString_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Locale *loc = (struct Locale *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    ULONG mtmpl = THUNK_A(1), margs = THUNK_A(2), off68[FS_MAXPOS + 2], offn[FS_MAXPOS + 2], result;
    const char *tmpl = (const char *)m68k_to_host(ctx, mtmpl);
    struct fs_arg args[FS_MAXPOS + 1];
    char buf[PCH_BUFLEN];
    struct pch_collect c = { buf, 0 };
    struct Hook h;
    UBYTE *stream = NULL;
    int max, p;

    if (!tmpl || !memchr(tmpl, 0, ctx->mem_size - mtmpl))
        return margs;               /* no template to read: nothing is taken from the stream either */
    if ((max = fs_template(tmpl, args)) < 0)
    {
        m68k_log(ctx, "%s: FormatString template \"%.40s\" is not converted: not formatted",
                 ctx->program_name[0] ? ctx->program_name : "68k program", tmpl);
        return margs;
    }
    off68[1] = offn[1] = 0;
    for (p = 1; p <= max; p++)
    {
        off68[p + 1] = off68[p] + args[p].size68;
        offn[p + 1] = offn[p] + args[p].sizen;
    }
    result = margs + off68[max + 1];
    if (!THUNK_A(3))
        return result;              /* no hook: the characters have nowhere to go */
    if (max)
    {
        if (!margs || !m68k_in_mem(ctx, margs, off68[max + 1]))
            return result;          /* the arguments are not all in the program's memory */
        if (!(stream = AllocMem(offn[max + 1], MEMF_ANY)))
            return result;
        for (p = 1; p <= max; p++)
        {
            const UBYTE *q = ctx->mem + margs + off68[p];
            UQUAD v = 0;
            UWORD w;
            ULONG l;

            for (int i = 0; i < args[p].size68; i++)
                v = v << 8 | q[i];
            if (args[p].kind == FS_SIGNED && args[p].size68 < 8 && (v >> (args[p].size68 * 8 - 1)) & 1)
                v |= ~(UQUAD)0 << (args[p].size68 * 8);
            if (args[p].kind == FS_STRING)
                v = (v && v < ctx->mem_size && memchr(ctx->mem + v, 0, ctx->mem_size - v)) ? (IPTR)(ctx->mem + v) : 0;
            switch (args[p].sizen)
            {
            case 2: w = (UWORD)v; memcpy(stream + offn[p], &w, 2); break;
            case 4: l = (ULONG)v; memcpy(stream + offn[p], &l, 4); break;
            default: memcpy(stream + offn[p], &v, 8); break;
            }
        }
    }
    memset(&h, 0, sizeof(h));
    h.h_Entry = (HOOKFUNC)pch_collect_func;
    h.h_Data  = &c;
    FormatString(loc, tmpl, (RAWARG)stream, &h);
    if (stream)
        FreeMem(stream, offn[max + 1]);
    pch_emit(ctx, THUNK_A(3), THUNK_A(0), &c, result);
    return result;
}

/* a native string the program reads: inside its memory as is, otherwise a
   copy in its memory, made again if the native text has changed */
static ULONG native_str_out(struct M68KEmuContext *ctx, CONST_STRPTR s)
{
    ULONG len, i, m;

    if (!s)
        return 0;
    if ((IPTR)s >= (IPTR)ctx->mem && (IPTR)s < (IPTR)ctx->mem + ctx->mem_size)
        return (ULONG)((IPTR)s - (IPTR)ctx->mem);
    len = strlen((const char *)s) + 1;
    for (i = 0; i < 64; i++)
        if (ctx->strcache[i].native == s && ctx->strcache[i].size == len &&
            !memcmp(ctx->mem + ctx->strcache[i].m68k, s, len))
            return ctx->strcache[i].m68k;
    if (!(m = M68KEmu_HeapAlloc(ctx, len, 0)))
        return 0;
    memcpy(ctx->mem + m, s, len);
    i = ctx->strcache_pos++ & 63;
    if (ctx->strcache[i].m68k)
        M68KEmu_HeapFree(ctx, ctx->strcache[i].m68k, ctx->strcache[i].size);
    ctx->strcache[i].native = s;
    ctx->strcache[i].m68k = m;
    ctx->strcache[i].size = len;
    return m;
}

/* locale -72: GetCatalogStr(A0=catalog, D0=stringNum, A1=defaultString) */
static IPTR thunk_locale_GetCatalogStr_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR cat = THUNK_A(0) ? THUNK_PTR(0) : NULL;
    ULONG def = THUNK_A(1);
    CONST_STRPTR s = GetCatalogStr(cat, THUNK_D(0), def ? (CONST_STRPTR)m68k_to_host(ctx, def) : NULL);
    return native_str_out(ctx, s);
}

/* locale -78: GetLocaleStr(A0=locale, D0=stringNum) */
static IPTR thunk_locale_GetLocaleStr_m(struct M68KEmuContext *ctx, void *cpu)
{
    return native_str_out(ctx, GetLocaleStr(THUNK_A(0) ? THUNK_PTR(0) : NULL, THUNK_D(0)));
}

/* ParseDate needs a character back from the hook on every call. */
static IPTR thunk_locale_ParseDate_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return FALSE;
}

const struct M68KThunkEntry m68kemu_thunks_locale_manual[] = {
    { 60, thunk_locale_FormatDate_m },
    { 66, thunk_locale_FormatString_m },
    { 72, thunk_locale_GetCatalogStr_m },
    { 78, thunk_locale_GetLocaleStr_m },
    { 162, thunk_locale_ParseDate_m },
};
const ULONG m68kemu_thunks_locale_manual_count = 5;

/* Write the AvailFonts() result in the 68k layout: the count word, the
   records of 10 bytes (14 with a tag pointer), the tag lists on word
   boundaries after the records, and the names packed backwards from 'end'.
   Without a buffer nothing is written; if 'fit_out' and 'fit_used_out' are
   given, record the longest prefix whose layout fits in 'limit' bytes.
   Native copies the names into its buffer, which ends at 'native_end'; a
   name is read only up to there and up to MAXFONTPATH - 1 characters, and
   a name pointer outside the buffer counts as an empty name.
   Returns the bytes the full layout takes. */
static ULONG availfonts_out(struct M68KEmuContext *ctx, ULONG buffer,
                            const UBYTE *native, const UBYTE *native_end,
                            UWORD count, BOOL tagged, ULONG end, ULONG limit,
                            UWORD *fit_out, ULONG *fit_used_out)
{
    const UBYTE *records = native;

    ULONG stride = tagged ? 14 : 10;
    ULONG tags = 2 + count * stride, names = 0;
    ULONG total = 2, fit_used = 2;
    UWORD fit = 0;
    BOOL fits = (limit >= 2);

    for (ULONG i = 0, record = 2; i < count; i++, record += stride)
    {
        struct TAvailFonts font = {0};
        ULONG len, rec_tags = 0;

        /* The native records start after a two byte header: copy them out */
        if (tagged)
        {
            memcpy(&font, native, sizeof(font));
            native += sizeof(font);
        }
        else
        {
            struct AvailFonts plain;

            memcpy(&plain, native, sizeof(plain));
            native += sizeof(plain);
            font.taf_Type = plain.af_Type;
            font.taf_Attr.tta_Name = plain.af_Attr.ta_Name;
            font.taf_Attr.tta_YSize = plain.af_Attr.ta_YSize;
            font.taf_Attr.tta_Style = plain.af_Attr.ta_Style;
            font.taf_Attr.tta_Flags = plain.af_Attr.ta_Flags;
        }

        const UBYTE *fname = (const UBYTE *)font.taf_Attr.tta_Name;
        ULONG max = 0;

        if (fname && fname >= records && fname < native_end)
            max = (ULONG)(native_end - fname) < MAXFONTPATH - 1 ?
                  (ULONG)(native_end - fname) : MAXFONTPATH - 1;
        for (len = 0; len < max && fname[len] != '\0'; len++)
            ;
        names += len + 1;
        if (buffer)
        {
            end -= len + 1;
            if (len)
                memcpy(ctx->mem + buffer + end, fname, len);
            ctx->mem[buffer + end + len] = '\0';
            m68k_write16(ctx, buffer + record, font.taf_Type);
            m68k_write32(ctx, buffer + record + 2, buffer + end);
            m68k_write16(ctx, buffer + record + 6, font.taf_Attr.tta_YSize);
            ctx->mem[buffer + record + 8] = font.taf_Attr.tta_Style;
            ctx->mem[buffer + record + 9] = font.taf_Attr.tta_Flags;
            if (tagged)
                m68k_write32(ctx, buffer + record + 10, font.taf_Attr.tta_Tags ? buffer + tags : 0);
        }

        if (font.taf_Attr.tta_Tags)
        {
            /* Native copies the tag list right below the name. Only the
               tag whose data is a plain number is passed on. */
            const UBYTE *items = (const UBYTE *)font.taf_Attr.tta_Tags;
            ULONG n = (items >= records && fname && fname > items && fname < native_end)
                ? (ULONG)((fname - items) / sizeof(struct TagItem))
                : 0;

            for (ULONG j = 0; j < n; j++)
            {
                struct TagItem item;

                memcpy(&item, items + j * sizeof(item), sizeof(item));
                if (item.ti_Tag == TAG_DONE)
                    break;
                if (item.ti_Tag != TA_DeviceDPI)
                    continue;
                if (buffer)
                {
                    m68k_write32(ctx, buffer + tags, TA_DeviceDPI);
                    m68k_write32(ctx, buffer + tags + 4, item.ti_Data);
                }
                tags += 8;
                rec_tags += 8;
            }
            if (buffer)
            {
                m68k_write32(ctx, buffer + tags, TAG_DONE);
                m68k_write32(ctx, buffer + tags + 4, 0);
            }
            tags += 8;
            rec_tags += 8;
        }

        total += stride + rec_tags + len + 1;
        if (fits && total <= limit)
        {
            fit = (UWORD)(i + 1);
            fit_used = total;
        }
        else
            fits = FALSE;
    }
    if (fit_out)
        *fit_out = fit;
    if (fit_used_out)
        *fit_used_out = fit_used;
    return tags + names;
}

/* diskfont -36: AvailFonts(A0=buffer, D0=bufBytes, D1=flags) -> D0=shortage.
   The native call fills a buffer of its own with native records, which are
   then written to the program's buffer in the 68k layout. When the buffer is
   too small for all fonts, the longest prefix that fits is written (count 0
   when not even the first font fits, untouched when shorter than 2 bytes)
   and the bytes still missing are returned. On a bridge-side failure, a
   usable buffer gets count 0 and 0 is returned so retry loops do not spin. */
static IPTR thunk_diskfont_AvailFonts_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG buffer = THUNK_A(0);
    LONG bytes = (LONG)THUNK_D(0), flags = (LONG)THUNK_D(1);
    BOOL tagged = (flags & AFF_TAGGED) != 0;
    BOOL usable = (buffer != 0 && bytes >= 2);
    LONG size;
    struct AvailFontsHeader *native = NULL;
    ULONG used, fit_used = 2;
    UWORD fit = 0;

    if (bytes < 0 || (bytes > 0 && (!m68k_in_mem(ctx, buffer, (ULONG)bytes) ||
                                    (ctx->low_guard && buffer < 0x400))))
        return 0;

    /* Start with an estimate so typical font lists complete in one scan. */
    size = 4096;
    if (bytes > 0)
    {
        ULONG est = (ULONG)bytes <= (16UL << 20) / 3 ? (ULONG)bytes * 3 : (16UL << 20);
        if (est > (ULONG)size)
            size = (LONG)est;
    }

    /* Ask native how much is missing and grow until the list fits */
    for (int tries = 0; tries < 8; tries++)
    {
        /* With AFF_TAGGED native counts a record without tags at the plain
           size and writes the tagged one. The extra room keeps those
           records inside the allocation, and records that reached the
           names and tags count as bytes missing. */
        ULONG pad = tagged ? ((ULONG)size / sizeof(struct AvailFonts)) *
            (sizeof(struct TAvailFonts) - sizeof(struct AvailFonts)) : 0;
        LONG shortage;

        if (size < 0 || (ULONG)size > (16UL << 20) || pad > (16UL << 20))
            goto fail;
        if (!(native = AllocVec((ULONG)size + pad, MEMF_ANY)))
            goto fail;
        shortage = AvailFonts((STRPTR)native, size, flags);
        if (!shortage && tagged && native->afh_NumEntries)
        {
            struct TAvailFonts last;
            const UBYTE *rows_end = (const UBYTE *)(native + 1) +
                native->afh_NumEntries * sizeof(last);
            const UBYTE *low;

            /* The last record's tags, or its name, are the lowest */
            memcpy(&last, rows_end - sizeof(last), sizeof(last));
            low = last.taf_Attr.tta_Tags ? (const UBYTE *)last.taf_Attr.tta_Tags
                                         : (const UBYTE *)last.taf_Attr.tta_Name;
            if (low && low < rows_end)
                shortage = (LONG)(rows_end - low);
        }
        if (!shortage)
            break;
        FreeVec(native);
        native = NULL;
        if (shortage < 0 || size > (LONG)(16UL << 20) - shortage)
            goto fail;
        size += shortage;
    }
    if (!native)
        goto fail;

    used = availfonts_out(ctx, 0, (const UBYTE *)(native + 1), (const UBYTE *)native + size,
                          native->afh_NumEntries, tagged, 0, (ULONG)bytes, &fit, &fit_used);
    if (usable)
    {
        m68k_write16(ctx, buffer, fit);
        if (fit)
            availfonts_out(ctx, buffer, (const UBYTE *)(native + 1), (const UBYTE *)native + size,
                           fit, tagged, fit_used, 0, NULL, NULL);
    }
    FreeVec(native);
    return used > (ULONG)bytes ? used - (ULONG)bytes : 0;

fail:
    if (usable)
        m68k_write16(ctx, buffer, 0);
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_diskfont_manual[] = {
    { 30, thunk_diskfont_OpenDiskFont_m },
    { 36, thunk_diskfont_AvailFonts_m },
    { 42, thunk_diskfont_NewFontContents_m },
    { 48, thunk_diskfont_DisposeFontContents_m },
};
const ULONG m68kemu_thunks_diskfont_manual_count = 4;

/* keymap -42: MapRawKey(A0=event, A1=buffer, D1=length, A2=keyMap) */
static IPTR thunk_keymap_MapRawKey_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mevent = THUNK_A(0), mbuffer = THUNK_A(1), mkeymap = THUNK_A(2);
    LONG length = (LONG)THUNK_D(1);
    struct InputEvent event = { 0 };
    struct KeyMap *keymap;
    UWORD classes;
    ULONG previous;

    if (!m68k_in_mem(ctx, mevent, 22))
        return 0;
    if (length < 0 || !m68k_in_mem(ctx, mbuffer, (ULONG)length))
        return (IPTR)(LONG)-1;

    /* Native MapRawKey reads a single event and ignores ie_NextEvent. */
    classes = m68k_read16(ctx, mevent + 4);
    event.ie_Class = (UBYTE)(classes >> 8);
    event.ie_SubClass = (UBYTE)classes;
    event.ie_Code = m68k_read16(ctx, mevent + 6);
    event.ie_Qualifier = m68k_read16(ctx, mevent + 8);
    previous = m68k_read32(ctx, mevent + 10);
    event.ie_Prev1DownCode = (UBYTE)(previous >> 24);
    event.ie_Prev1DownQual = (UBYTE)(previous >> 16);
    event.ie_Prev2DownCode = (UBYTE)(previous >> 8);
    event.ie_Prev2DownQual = (UBYTE)previous;
    event.ie_TimeStamp.tv_secs = m68k_read32(ctx, mevent + 14);
    event.ie_TimeStamp.tv_micro = m68k_read32(ctx, mevent + 18);

    keymap = m68k_to_host_or_shadow(ctx, mkeymap);
    /* Use the default for a program-owned KeyMap. Its tables hold 68k pointers. */
    if (keymap == m68k_to_host(ctx, mkeymap))
        keymap = NULL;

    return (IPTR)(LONG)MapRawKey(&event, m68k_to_host(ctx, mbuffer), length, keymap);
}

const struct M68KThunkEntry m68kemu_thunks_keymap_manual[] = {
    { 42, thunk_keymap_MapRawKey_m },
};
const ULONG m68kemu_thunks_keymap_manual_count = 1;

/* layers.library. Zero and one are backfill controls in both directions.
   A program hook gets the same default as WA_BackFill. A native hook
   that an installer returned comes back as a handle and stays native.
   Below the handles every other value is the program's, also where an
   old shadow entry gives that address to a native object. */
static BOOL layer_program_hook(ULONG value)
{
    return value > 1 && value < M68KEMU_HANDLE_BASE;
}

static struct Hook *layer_backfill(struct M68KEmuContext *ctx, ULONG value)
{
    if (value == 1)
        return LAYERS_NOBACKFILL;
    if (layer_program_hook(value))
        return LAYERS_BACKFILL;
    return (struct Hook *)m68k_to_host_or_shadow(ctx, value);
}

/* A Layer_Info that the program allocated keeps its backfill hook in
   program memory, and layers gives it to the hidden layer behind the
   others. Whatever is stored there, only the two controls stay. */
static struct Layer_Info *layer_info(struct M68KEmuContext *ctx, ULONG addr)
{
    struct Layer_Info *li = (struct Layer_Info *)m68k_to_host_or_shadow(ctx, addr);
    const UBYTE *p = (const UBYTE *)li;

    if (p >= ctx->mem && p < ctx->mem + ctx->mem_size
        && InstallLayerInfoHook(li, LAYERS_BACKFILL) == LAYERS_NOBACKFILL)
        InstallLayerInfoHook(li, LAYERS_NOBACKFILL);
    return li;
}

static IPTR layer_previous(struct M68KEmuContext *ctx, const struct Hook *hook)
{
    if (hook == LAYERS_NOBACKFILL)
        return 1;
    return m68k_native_out(ctx, (APTR)hook);
}

static IPTR thunk_layers_InstallLayerHook_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct Layer *layer = (struct Layer *)m68k_to_host_or_shadow(ctx, THUNK_A(0));

    return layer_previous(ctx, InstallLayerHook(layer, layer_backfill(ctx, THUNK_A(1))));
}

static IPTR thunk_layers_InstallLayerInfoHook_m(struct M68KEmuContext *ctx, void *cpu)
{
    return layer_previous(ctx, InstallLayerInfoHook(layer_info(ctx, THUNK_A(0)),
        layer_backfill(ctx, THUNK_A(1))));
}

static IPTR thunk_layers_DoHookClipRects_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG hook = THUNK_A(0), addr = THUNK_A(2);
    struct Rectangle rect;

    /* The program's rectangle is in 68k byte order. */
    if (!layer_program_hook(hook) && m68k_in_mem(ctx, addr, 8) && rect_in(ctx, addr, &rect))
        DoHookClipRects(layer_backfill(ctx, hook), resolve_rp(ctx, THUNK_A(1)), &rect);
    return 0;
}

static IPTR thunk_layers_CreateUpfrontLayer_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap *bm = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(1));
    struct BitMap *bm2 = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(2));
    struct Layer *l = CreateUpfrontLayer(layer_info(ctx, THUNK_A(0)), bm,
        THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4), bm2);

    return l ? shadow_create_by_name(ctx, "Layer", l) : 0;
}

static IPTR thunk_layers_CreateBehindLayer_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap *bm = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(1));
    struct BitMap *bm2 = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(2));
    struct Layer *l = CreateBehindLayer(layer_info(ctx, THUNK_A(0)), bm,
        THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4), bm2);

    return l ? shadow_create_by_name(ctx, "Layer", l) : 0;
}

static IPTR thunk_layers_CreateUpfrontHookLayer_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap *bm = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(1));
    struct BitMap *bm2 = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(2));
    struct Layer *l = CreateUpfrontHookLayer(layer_info(ctx, THUNK_A(0)), bm,
        THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4),
        layer_backfill(ctx, THUNK_A(3)), bm2);

    return l ? shadow_create_by_name(ctx, "Layer", l) : 0;
}

static IPTR thunk_layers_CreateBehindHookLayer_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap *bm = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(1));
    struct BitMap *bm2 = (struct BitMap *)m68k_to_host_or_shadow(ctx, THUNK_A(2));
    struct Layer *l = CreateBehindHookLayer(layer_info(ctx, THUNK_A(0)), bm,
        THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4),
        layer_backfill(ctx, THUNK_A(3)), bm2);

    return l ? shadow_create_by_name(ctx, "Layer", l) : 0;
}

/* The list conversion leaves this value as the program gave it. */
static BOOL layer_hook_tag(ULONG tag)
{
    return tag == LA_BackfillHook;
}

static struct TagItem *layer_tags(struct M68KEmuContext *ctx, ULONG addr)
{
    struct TagItem *tags = m68k_to_native_taglist_typed(ctx, addr, layer_hook_tag);

    for (struct TagItem *t = tags; t && t->ti_Tag != TAG_DONE; t++)
    {
        if (t->ti_Tag == LA_ShapeHook && t->ti_Data)
        {
            t->ti_Tag = TAG_IGNORE;
            t->ti_Data = 0;
        }
        if (t->ti_Tag == LA_BackfillHook)
            t->ti_Data = (IPTR)layer_backfill(ctx, t->ti_Data);
    }
    return tags;
}

static IPTR thunk_layers_CreateUpfrontLayerTagList_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct TagItem *tags = layer_tags(ctx, THUNK_A(2));
    struct Layer *l = CreateUpfrontLayerTagList(layer_info(ctx, THUNK_A(0)), THUNK_PTR(1),
        THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4), tags);

    if (tags) FreeVec(tags);
    return m68k_native_out(ctx, l);
}

static IPTR thunk_layers_CreateBehindLayerTagList_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct TagItem *tags = layer_tags(ctx, THUNK_A(2));
    struct Layer *l = CreateBehindLayerTagList(layer_info(ctx, THUNK_A(0)), THUNK_PTR(1),
        THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4), tags);

    if (tags) FreeVec(tags);
    return m68k_native_out(ctx, l);
}

static IPTR thunk_layers_ChangeLayerShape_m(struct M68KEmuContext *ctx, void *cpu)
{
    if (THUNK_A(2))
        return 0;
    return m68k_native_out(ctx, ChangeLayerShape(THUNK_PTR(0), THUNK_PTR(1), NULL));
}

static IPTR thunk_layers_CollectPixelsLayer_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_layers_manual[] = {
    { 36, thunk_layers_CreateUpfrontLayer_m },
    { 42, thunk_layers_CreateBehindLayer_m },
    { 186, thunk_layers_CreateUpfrontHookLayer_m },
    { 192, thunk_layers_CreateBehindHookLayer_m },
    { 198, thunk_layers_InstallLayerHook_m },
    { 204, thunk_layers_InstallLayerInfoHook_m },
    { 216, thunk_layers_DoHookClipRects_m },
    { 222, thunk_layers_ChangeLayerShape_m },
    { 234, thunk_layers_CreateUpfrontLayerTagList_m },
    { 240, thunk_layers_CreateBehindLayerTagList_m },
    { 270, thunk_layers_CollectPixelsLayer_m },
};
const ULONG m68kemu_thunks_layers_manual_count = sizeof(m68kemu_thunks_layers_manual) / sizeof(m68kemu_thunks_layers_manual[0]);

/* ── Graphics manual thunks (shadow RastPort) ── */
static ULONG video_viewport(struct M68KEmuContext *ctx, struct ViewPort *vp)
{
    IPTR offset = (IPTR)vp - (IPTR)ctx->mem;

    if (!vp)
        return 0;
    if (offset < ctx->mem_size)
        return (ULONG)offset;
    /* A Screen already has its ViewPort at a fixed address. */
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].type == 6 &&
            ctx->shadow_map[i].native_ptr == vp)
            return ctx->shadow_map[i].m68k_addr;
    return shadow_create_by_name(ctx, "ViewPort", vp);
}

static ULONG video_extra(struct M68KEmuContext *ctx, struct ViewPortExtra *extra)
{
    IPTR offset = (IPTR)extra - (IPTR)ctx->mem;
    ULONG m;

    /* A previous SET can have supplied the program's own structure. */
    if (offset < ctx->mem_size)
        return (ULONG)offset;
    m = shadow_create_by_name(ctx, "ViewPortExtra", extra);
    if (!m)
        return 0;
    /* The layout copies DisplayClip. Link the ViewPort and fill the public
       fields between DriverData and cop1ptr that the layout skips. */
    m68k_write32(ctx, m + 24, video_viewport(ctx, extra->ViewPort));
    m68k_write16(ctx, m + 48, extra->Flags);
    for (unsigned i = 0; i < 2; i++)
    {
        m68k_write16(ctx, m + 50 + 4 * i, extra->Origin[i].x);
        m68k_write16(ctx, m + 52 + 4 * i, extra->Origin[i].y);
    }
    return m;
}

static ULONG video_data(struct M68KEmuContext *ctx, const struct TagItem *reply)
{
    if (!reply->ti_Data)
        return 0;
    switch (reply->ti_Tag)
    {
    case VTAG_VIEWPORTEXTRA_SET:
        return video_extra(ctx, (struct ViewPortExtra *)reply->ti_Data);
    case VTAG_ATTACH_CM_SET:
        return video_viewport(ctx, (struct ViewPort *)reply->ti_Data);
    case VTAG_NORMAL_DISP_SET:
    case VTAG_COERCE_DISP_SET:
        return m68k_bptr_out(ctx, (BPTR)reply->ti_Data);
    case VTAG_BATCH_ITEMS_SET:
    case VTAG_ALPHAHOOK_SET:
        return 0;
    default:
        return (ULONG)reply->ti_Data;
    }
}

/* -708: VideoControl(A0=cm, A1=tags). A bad tag need not prevent replies
   to other items. Walk the same effective items as the flattened array. */
static IPTR thunk_gfx_VideoControl_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ColorMap *cm = THUNK_PTR(0);
    ULONG state = THUNK_A(1);
    struct TagItem *tags = m68k_to_native_taglist(ctx, state);
    ULONG result;

    for (struct TagItem *t = tags; t && t->ti_Tag != TAG_DONE; t++)
    {
        if (t->ti_Tag == VTAG_ALPHAHOOK_SET && t->ti_Data)
        {
            t->ti_Tag = TAG_IGNORE;
            t->ti_Data = 0;
        }
        /* Native traversal must not continue in an unconverted list. */
        if (t->ti_Tag == VTAG_NEXTBUF_CM)
            t->ti_Data = 0;
    }
    result = VideoControl(cm, tags);

    if (!tags)
        return result;
    for (struct TagItem *t = tags; t->ti_Tag != TAG_DONE; t++)
    {
        ULONG item = m68k_next_tag(ctx, &state);
        ULONG data;

        if (!item)
            break;
        /* Every in-place answer changes ti_Tag. Leave translated inputs alone. */
        if (t->ti_Tag == TAG_IGNORE || m68k_read32(ctx, item) == t->ti_Tag)
            continue;
        data = video_data(ctx, t);
        m68k_write32(ctx, item + 4, data);
        /* Keep GET on projection failure. A native NULL is a valid reply. */
        if (data || !t->ti_Data)
            m68k_write32(ctx, item, t->ti_Tag);
    }
    FreeVec(tags);
    return result;
}

/* -792: GetVPModeID(A0=vp) -> D0=modeID. A ViewPort the program found through
   an untranslated pointer resolves to nothing; answer INVALID_ID instead of
   handing graphics.library a NULL. */
static IPTR thunk_graphics_GetVPModeID_checked(struct M68KEmuContext *ctx, void *cpu)
{
    struct ViewPort *vp = (struct ViewPort *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    if (!vp)
    {
        bug("[m68kemu] GetVPModeID: ViewPort %08lx unknown\n", (unsigned long)THUNK_A(0));
        return (IPTR)0xFFFFFFFFUL;      /* INVALID_ID */
    }
    return (IPTR)GetVPModeID(vp);
}

/* -942: ChangeVPBitMap(A0=vp, A1=bm, A2=db). Native ChangeVPBitMap() stores
   bm in vp->RasInfo->BitMap past the call and replies through db's native
   messages, so only a native ViewPort (a handle, or the type-6 shadow that
   open_screen() registers at ms + M68K_SCR_VIEWPORT), a native HIDD BitMap
   (including a screen's sc_BitMap) and a native DBufInfo handle may reach it.
   Structures in program memory, shadows of other types, non-HIDD planar BitMaps
   and NULL make no native call. Handles are untyped, so a handle of the wrong
   type cannot be told apart here. */
static IPTR thunk_gfx_ChangeVPBitMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mvp = THUNK_A(0), mbm = THUNK_A(1), mdb = THUNK_A(2);
    struct ViewPort *vp = NULL;
    struct BitMap *bm;
    struct DBufInfo *db = NULL;

    if (!mvp || !mdb)
        return 0;
    if (mvp >= M68KEMU_HANDLE_BASE)
    {
        if (((mvp - M68KEMU_HANDLE_BASE) & 3) == 0 &&
            (mvp - M68KEMU_HANDLE_BASE) / 4 < ctx->num_handles && ctx->handles)
            vp = (struct ViewPort *)ctx->handles[(mvp - M68KEMU_HANDLE_BASE) / 4];
    }
    else
    {
        for (UWORD i = 0; i < ctx->num_shadows; i++)
        {
            if (ctx->shadow_map[i].m68k_addr == mvp && ctx->shadow_map[i].type == 6)
            {
                vp = (struct ViewPort *)ctx->shadow_map[i].native_ptr;
                break;
            }
        }
    }
    if (mdb >= M68KEMU_HANDLE_BASE &&
        ((mdb - M68KEMU_HANDLE_BASE) & 3) == 0 &&
        (mdb - M68KEMU_HANDLE_BASE) / 4 < ctx->num_handles && ctx->handles)
        db = (struct DBufInfo *)ctx->handles[(mdb - M68KEMU_HANDLE_BASE) / 4];
    bm = m68k_bitmap_in(ctx, mbm, NULL);
    if (!vp || !bm || bm->pad != HIDD_BM_PAD_MAGIC || !db)
        return 0;
    ChangeVPBitMap(vp, bm, db);
    return 0;
}

/* Area fills: the program's AreaInfo and TmpRas are m68k structures it
   hangs on its own RastPort. They get native twins (InitArea/InitTmpRas),
   and the twins are put on the native RastPort before each area call. */
static APTR gfx_own(struct M68KEmuContext *ctx, ULONG size)
{
    return m68k_gfx_own(ctx, size);
}

static struct RastPort *area_rp(struct M68KEmuContext *ctx, ULONG mrp)
{
    struct RastPort *rp = resolve_rp(ctx, mrp);
    if (rp && mrp && mrp < ctx->mem_size)
    {
        struct AreaInfo *ai = shadow_lookup(ctx, m68k_read32(ctx, mrp + M68K_RP_AREAINFO));
        struct TmpRas *tr = shadow_lookup(ctx, m68k_read32(ctx, mrp + M68K_RP_TMPRAS));
        if (ai) rp->AreaInfo = ai;
        if (tr) rp->TmpRas = tr;
    }
    return rp;
}

/* -282: InitArea(A0=areaInfo, A1=buffer, D0=maxVectors) */
static IPTR thunk_gfx_InitArea_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mai = THUNK_A(0);
    WORD n = (WORD)THUNK_D(0);
    struct AreaInfo *ai = shadow_lookup(ctx, mai);
    APTR buf;
    if (!mai || n <= 0) return 0;
    if (!ai)
    {
        if (!(ai = gfx_own(ctx, sizeof(*ai)))) return 0;
        shadow_register(ctx, mai, ai, 40);
    }
    else
        m68k_gfx_disown(ctx, ai->VctrTbl);
    if ((buf = gfx_own(ctx, n * 5 + 16)))
        InitArea(ai, buf, n);
    return 0;
}

/* -468: InitTmpRas(A0=tmpRas, A1=buffer, D0=size) -> D0=tmpRas */
static IPTR thunk_gfx_InitTmpRas_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mtr = THUNK_A(0);
    struct TmpRas *tr = shadow_lookup(ctx, mtr);
    if (!mtr) return 0;
    if (!tr)
    {
        if (!(tr = gfx_own(ctx, sizeof(*tr)))) return 0;
        shadow_register(ctx, mtr, tr, 41);
    }
    InitTmpRas(tr, THUNK_PTR(1), THUNK_D(0));
    return mtr;
}

/* -186: AreaEllipse(A1=rp, D0=cx, D1=cy, D2=a, D3=b) */
static IPTR thunk_gfx_AreaEllipse_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = area_rp(ctx, THUNK_A(1));
    if (!rp) return (IPTR)-1;
    return (IPTR)(ULONG)AreaEllipse(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1), (WORD)THUNK_D(2), (WORD)THUNK_D(3));
}

/* -252: AreaMove(A1=rp, D0=x, D1=y) */
static IPTR thunk_gfx_AreaMove_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = area_rp(ctx, THUNK_A(1));
    if (!rp) return (IPTR)-1;
    return (IPTR)(ULONG)AreaMove(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1));
}

/* -258: AreaDraw(A1=rp, D0=x, D1=y) */
static IPTR thunk_gfx_AreaDraw_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = area_rp(ctx, THUNK_A(1));
    if (!rp) return (IPTR)-1;
    return (IPTR)(ULONG)AreaDraw(rp, (WORD)THUNK_D(0), (WORD)THUNK_D(1));
}

/* -264: AreaEnd(A1=rp) */
static IPTR thunk_gfx_AreaEnd_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = area_rp(ctx, THUNK_A(1));
    struct M68KRPAreaPtrn pat;
    IPTR rc;

    if (!rp) return (IPTR)-1;
    rp_areaptrn_in(ctx, THUNK_A(1), rp, &pat);
    rc = (IPTR)(ULONG)AreaEnd(rp);
    rp_areaptrn_out(rp, &pat);
    return rc;
}

/* -330: Flood(A1=rp, D2=mode, D0=x, D1=y) */
static IPTR thunk_gfx_Flood_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = area_rp(ctx, THUNK_A(1));
    struct M68KRPAreaPtrn pat;
    IPTR rc;

    if (!rp) return 0;
    rp_areaptrn_in(ctx, THUNK_A(1), rp, &pat);
    rc = (IPTR)Flood(rp, THUNK_D(2), (WORD)THUNK_D(0), (WORD)THUNK_D(1));
    rp_areaptrn_out(rp, &pat);
    return rc;
}

/* graphics -888: report the chip revision advertised in the 68k GfxBase. */
static IPTR thunk_gfx_SetChipRev_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG base = M68KEmu_FindLibBase(ctx, "graphics.library");

    (void)cpu;
    return base ? ctx->mem[base + M68K_GB_CHIPREVBITS0] : 0;
}

/* The program's bitplanes behind its screen changed in a rectangle: put the
   recomposed pixels on the native screen in one go. */
static void planar_refresh(struct M68KEmuContext *ctx, LONG x0, LONG y0, LONG w, LONG h)
{
    struct Screen *scr = (struct Screen *)ctx->plane_screen;
    UBYTE *row;
    LONG x, y;

    if (!scr || w <= 0 || h <= 0)
        return;
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 + w > (LONG)(ctx->plane_bpr * 8)) w = ctx->plane_bpr * 8 - x0;
    if (y0 + h > (LONG)ctx->plane_rows) h = ctx->plane_rows - y0;
    if (w <= 0 || h <= 0 || !(row = AllocVec(w, MEMF_ANY)))
        return;
    for (y = y0; y < y0 + h; y++)
    {
        for (x = 0; x < w; x++)
        {
            UBYTE pen = 0;
            ULONG xb = (x0 + x) >> 3, bit = 0x80 >> ((x0 + x) & 7), p;
            for (p = 0; p < ctx->plane_depth; p++)
                if (ctx->mem[ctx->plane_base + p * ctx->plane_size + y * ctx->plane_bpr + xb] & bit)
                    pen |= (UBYTE)(1 << p);
            row[x] = pen;
        }
        WriteChunkyPixels(&scr->RastPort, x0, y, x0 + w - 1, y, row, w);
    }
    FreeVec(row);
}


static BOOL bitmap_view(struct M68KEmuContext *ctx, ULONG mbm, struct M68KBitMapView *v)
{
    if (!m68k_in_mem(ctx, mbm, 40) || shadow_lookup(ctx, mbm))
        return FALSE;
    v->bpr = m68k_read16(ctx, mbm);
    v->rows = m68k_read16(ctx, mbm + 2);
    v->depth = ctx->mem[mbm + 5];
    if (v->depth > 8) v->depth = 8;
    for (int i = 0; i < 8; i++)
        v->planes[i] = m68k_read32(ctx, mbm + 8 + 4 * i);
    return TRUE;
}

/* a native BitMap over an m68k one's planes (planar, so the bytes match) */
static void bitmap_native(struct M68KEmuContext *ctx, struct M68KBitMapView *v, struct BitMap *nb)
{
    memset(nb, 0, sizeof(*nb));
    nb->BytesPerRow = v->bpr;
    nb->Rows = v->rows;
    nb->Depth = v->depth;
    for (ULONG i = 0; i < v->depth; i++)
    {
        ULONG pl = v->planes[i];
        nb->Planes[i] = pl == 0xFFFFFFFF ? (PLANEPTR)-1 : (pl && pl < ctx->mem_size ? (PLANEPTR)(ctx->mem + pl) : NULL);
    }
}

static inline UBYTE minterm_bit(UBYTE m, UBYTE b, UBYTE c)
{
    return ((m & 0x80) && b && c) || ((m & 0x40) && b && !c) || ((m & 0x20) && !b && c) || ((m & 0x10) && !b && !c);
}

/* -30: BltBitMap(A0=src, D0=srcX, D1=srcY, A1=dst, D2=dstX, D3=dstY, D4=w, D5=h,
   D6=minterm, D7=mask, A2=tempA) -> D0=planes */
static IPTR thunk_gfx_BltBitMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG msrc = THUNK_A(0), mdst = THUNK_A(1);
    LONG sx = (WORD)THUNK_D(0), sy = (WORD)THUNK_D(1), dx = (WORD)THUNK_D(2), dy = (WORD)THUNK_D(3);
    LONG w = (WORD)THUNK_D(4), h = (WORD)THUNK_D(5);
    UBYTE minterm = (UBYTE)THUNK_D(6), mask = (UBYTE)THUNK_D(7);
    struct M68KBitMapView vs, vd;
    BOOL ms = bitmap_view(ctx, msrc, &vs), md = bitmap_view(ctx, mdst, &vd);
    LONG planes = 0;

    if (w <= 0 || h <= 0)
        return 0;
    if (ms && md)
    {
        UBYTE *bits;
        ULONG p;
        LONG x, y;

        /* clip to both bitmaps */
        if (sx < 0) { w += sx; dx -= sx; sx = 0; }
        if (sy < 0) { h += sy; dy -= sy; sy = 0; }
        if (dx < 0) { w += dx; sx -= dx; dx = 0; }
        if (dy < 0) { h += dy; sy -= dy; dy = 0; }
        if (sx + w > (LONG)(vs.bpr * 8)) w = vs.bpr * 8 - sx;
        if (dx + w > (LONG)(vd.bpr * 8)) w = vd.bpr * 8 - dx;
        if (sy + h > (LONG)vs.rows) h = vs.rows - sy;
        if (dy + h > (LONG)vd.rows) h = vd.rows - dy;
        if (w <= 0 || h <= 0 || !(bits = AllocVec(w * h, MEMF_ANY)))
            return 0;
        for (p = 0; p < vd.depth; p++)
        {
            ULONG sp = p < vs.depth ? vs.planes[p] : 0, dp = vd.planes[p];
            if (!(mask & (1 << p)) || !dp || dp == 0xFFFFFFFF)
                continue;
            /* read the source rectangle first: source and destination may overlap */
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                {
                    UBYTE b = 0;
                    if (sp == 0xFFFFFFFF) b = 1;
                    else if (sp)
                    {
                        ULONG a = sp + (sy + y) * vs.bpr + ((sx + x) >> 3);
                        b = a < ctx->mem_size && (ctx->mem[a] & (0x80 >> ((sx + x) & 7))) ? 1 : 0;
                    }
                    bits[y * w + x] = b;
                }
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                {
                    ULONG a = dp + (dy + y) * vd.bpr + ((dx + x) >> 3);
                    UBYTE bit = 0x80 >> ((dx + x) & 7);
                    if (a >= ctx->mem_size) continue;
                    if (minterm_bit(minterm, bits[y * w + x], (ctx->mem[a] & bit) != 0))
                        ctx->mem[a] |= bit;
                    else
                        ctx->mem[a] &= ~bit;
                }
            planes++;
        }
        FreeVec(bits);
    }
    else
    {
        struct BitMap nbs, nbd, *src, *dst;
        if (ms) { bitmap_native(ctx, &vs, &nbs); src = &nbs; }
        else src = (struct BitMap *)shadow_lookup(ctx, msrc);
        if (md) { bitmap_native(ctx, &vd, &nbd); dst = &nbd; }
        else dst = (struct BitMap *)shadow_lookup(ctx, mdst);
        if (!src || !dst)
            return 0;
        planes = BltBitMap(src, sx, sy, dst, dx, dy, w, h, minterm, mask, NULL);
    }
    /* the planes behind the program's screen: show the change */
    if (md && vd.planes[0] == ctx->plane_base && ctx->plane_base)
        planar_refresh(ctx, dx, dy, w, h);
    return (IPTR)planes;
}

/* Native BitMapScale() walks the planes of a plain BitMap with neither
   clipping nor plane checks, so a BitMap over the program's planes must
   hold the whole rectangle, and each plane it touches must lie in program
   memory. */
static BOOL scale_bitmap_ok(struct M68KEmuContext *ctx, const struct BitMap *bm,
                            ULONG x, ULONG y, ULONG w, ULONG h, ULONG depth)
{
    ULONG size = (ULONG)bm->BytesPerRow * bm->Rows;

    if (x + w > (ULONG)bm->BytesPerRow * 8 || y + h > bm->Rows)
        return FALSE;
    if (depth > 8)
        depth = 8;
    for (ULONG i = 0; i < depth; i++)
    {
        PLANEPTR pl = bm->Planes[i];
        if (!pl || pl == (PLANEPTR)-1 || !m68k_in_mem(ctx, host_to_m68k(ctx, pl), size))
            return FALSE;
    }
    return TRUE;
}

/* -678: BitMapScale(A0=BitScaleArgs). The program's block has two 4-byte
   BitMap addresses where native has pointers, so a native copy is filled
   from it and the destination size native works out is written back. */
static IPTR thunk_gfx_BitMapScale_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mbsa = THUNK_A(0);
    struct BitScaleArgs args;
    struct BitMap src, dst;

    if (!m68k_in_mem(ctx, mbsa, 48))
        return 0;

    ULONG msrc = m68k_read32(ctx, mbsa + 24), mdst = m68k_read32(ctx, mbsa + 28);
    /* native refuses one BitMap as both source and destination, which two
       scratch copies of it would hide */
    if (msrc == mdst)
        return 0;
    args.bsa_SrcBitMap = m68k_bitmap_in(ctx, msrc, &src);
    args.bsa_DestBitMap = m68k_bitmap_in(ctx, mdst, &dst);
    if (!args.bsa_SrcBitMap || !args.bsa_DestBitMap)
        return 0;

    args.bsa_SrcX        = m68k_read16(ctx, mbsa + 0);
    args.bsa_SrcY        = m68k_read16(ctx, mbsa + 2);
    args.bsa_SrcWidth    = m68k_read16(ctx, mbsa + 4);
    args.bsa_SrcHeight   = m68k_read16(ctx, mbsa + 6);
    args.bsa_XSrcFactor  = m68k_read16(ctx, mbsa + 8);
    args.bsa_YSrcFactor  = m68k_read16(ctx, mbsa + 10);
    args.bsa_DestX       = m68k_read16(ctx, mbsa + 12);
    args.bsa_DestY       = m68k_read16(ctx, mbsa + 14);
    args.bsa_DestWidth   = m68k_read16(ctx, mbsa + 16);
    args.bsa_DestHeight  = m68k_read16(ctx, mbsa + 18);
    args.bsa_XDestFactor = m68k_read16(ctx, mbsa + 20);
    args.bsa_YDestFactor = m68k_read16(ctx, mbsa + 22);
    args.bsa_Flags       = m68k_read32(ctx, mbsa + 32);
    args.bsa_XDDA        = m68k_read16(ctx, mbsa + 36);
    args.bsa_YDDA        = m68k_read16(ctx, mbsa + 38);
    args.bsa_Reserved1   = (LONG)m68k_read32(ctx, mbsa + 40);
    args.bsa_Reserved2   = (LONG)m68k_read32(ctx, mbsa + 44);

    /* the size native will scale to; an empty one touches no plane */
    UWORD dw = ScalerDiv(args.bsa_SrcWidth, args.bsa_XDestFactor, args.bsa_XSrcFactor);
    UWORD dh = ScalerDiv(args.bsa_SrcHeight, args.bsa_YDestFactor, args.bsa_YSrcFactor);
    BOOL own_dst = args.bsa_DestBitMap == &dst;
    if (dw && dh)
    {
        BOOL own_src = args.bsa_SrcBitMap == &src;

        /* native touches planes up to the smaller depth of two plain BitMaps;
           next to a native BitMap all of the program's planes count */
        if (own_src && !scale_bitmap_ok(ctx, &src, args.bsa_SrcX, args.bsa_SrcY,
                                        args.bsa_SrcWidth, args.bsa_SrcHeight,
                                        own_dst && dst.Depth < src.Depth ? dst.Depth : src.Depth))
            return 0;
        if (own_dst && !scale_bitmap_ok(ctx, &dst, args.bsa_DestX, args.bsa_DestY, dw, dh,
                                        own_src && src.Depth < dst.Depth ? src.Depth : dst.Depth))
            return 0;
    }

    BitMapScale(&args);
    m68k_write16(ctx, mbsa + 16, args.bsa_DestWidth);
    m68k_write16(ctx, mbsa + 18, args.bsa_DestHeight);

    /* the planes behind the program's screen: show the change */
    if (own_dst && ctx->plane_base && dst.Planes[0] == ctx->mem + ctx->plane_base)
        planar_refresh(ctx, args.bsa_DestX, args.bsa_DestY, args.bsa_DestWidth, args.bsa_DestHeight);
    return 0;
}

/* -1206: UpdateBitMap(A0=bitmap, D0=x, D1=y, D2=width, D3=height).
   Native UpdateBitMap() requires a HIDD BitMap (bm->pad == HIDD_BM_PAD_MAGIC).
   Resolve shadowed, handle and screen BitMaps; refresh mirrored screen planes
   when given the screen's planar BitMap; ignore non-HIDD planar BitMaps. */
static IPTR thunk_gfx_UpdateBitMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    UWORD x = (UWORD)THUNK_D(0), y = (UWORD)THUNK_D(1);
    UWORD w = (UWORD)THUNK_D(2), h = (UWORD)THUNK_D(3);
    struct BitMap scratch, *bm = m68k_bitmap_in(ctx, THUNK_A(0), &scratch);

    if (!bm)
        return 0;
    if (bm == &scratch)
    {
        if (ctx->plane_base && scratch.Planes[0] == ctx->mem + ctx->plane_base)
            planar_refresh(ctx, x, y, w, h);
        return 0;
    }
    if (bm->pad == HIDD_BM_PAD_MAGIC)
        UpdateBitMap(bm, x, y, w, h);
    return 0;
}

/* graphics -270: WaitTOF(); the wait of a program that polls instead of reading a port */
static IPTR thunk_gfx_WaitTOF_m(struct M68KEmuContext *ctx, void *cpu)
{
    m68k_window_flags_in(ctx);
    if (m68k_chipset_wait_armed(ctx, cpu))
        m68k_delay_ticks(ctx, 1);
    else
        WaitTOF();
    idcmp_publish(ctx);
    return 0;
}

/* A program often ends without giving back the pens it obtained on a
   shared screen, which then stay allocated for good. Count every obtain
   that succeeds; when the table is full the pen is simply not counted. */
static void pen_obtained(struct M68KEmuContext *ctx, struct ColorMap *cm, LONG pen)
{
    if (!cm || pen < 0)
        return;

    for (ULONG i = 0; i < ctx->num_pens; i++)
    {
        struct M68KPen *record = &ctx->pens[i];
        if (record->cm == cm && record->pen == (ULONG)pen)
        {
            if (record->count < ~(ULONG)0)
                record->count++;
            return;
        }
    }

    if (ctx->num_pens < M68KEMU_MAX_PENS)
        ctx->pens[ctx->num_pens++] = (struct M68KPen){cm, (ULONG)pen, 1};
}

/* When the program ends: give back what it still holds, but only on a
   ColorMap that still belongs to an open screen. The lock keeps those
   screens open until their pens are released. */
void m68k_pens_cleanup(struct M68KEmuContext *ctx)
{
    if (!ctx->num_pens)
        return;
    if (!IntuitionBase)
    {
        ctx->num_pens = 0;
        return;
    }

    ULONG ilock = LockIBase(0);
    for (ULONG i = 0; i < ctx->num_pens; i++)
    {
        const struct M68KPen *record = &ctx->pens[i];
        for (struct Screen *scr = IntuitionBase->FirstScreen; scr; scr = scr->NextScreen)
        {
            if (scr->ViewPort.ColorMap == record->cm)
            {
                for (ULONG left = record->count; left; left--)
                    ReleasePen(record->cm, record->pen);
                break;
            }
        }
    }
    UnlockIBase(ilock);
    ctx->num_pens = 0;
}

/* graphics -840: ObtainBestPenA(A0=cm, D1/D2/D3=RGB, A1=tags) */
static IPTR thunk_gfx_ObtainBestPenA_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ColorMap *cm = THUNK_PTR(0);
    ULONG r = THUNK_D(1), g = THUNK_D(2), b = THUNK_D(3);
    if (!cm)
        return (IPTR)-1;
    struct TagItem *tags = m68k_to_native_taglist(ctx, THUNK_A(1));
    LONG pen = ObtainBestPenA(cm, r, g, b, tags);
    if (tags) FreeVec(tags);
    pen_obtained(ctx, cm, pen);
    return (IPTR)pen;
}

/* graphics -948: ReleasePen(A0=cm, D0=pen) */
static IPTR thunk_gfx_ReleasePen_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ColorMap *cm = THUNK_PTR(0);
    ULONG pen = THUNK_D(0);
    if (!cm)
        return 0;
    ReleasePen(cm, pen);
    for (ULONG i = 0; i < ctx->num_pens; i++)
    {
        struct M68KPen *record = &ctx->pens[i];
        if (record->cm == cm && record->pen == pen)
        {
            if (--record->count == 0)
                *record = ctx->pens[--ctx->num_pens];
            break;
        }
    }
    return 0;
}

/* graphics -576: FreeColorMap(A0=colormap) */
static IPTR thunk_gfx_FreeColorMap_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ColorMap *cm = (struct ColorMap *)m68k_to_host_or_shadow(ctx, THUNK_A(0));
    pens_forget(ctx, cm);
    FreeColorMap(cm);
    return 0;
}

/* graphics -954: ObtainPen(A0=cm, D0=requested pen, D1/D2/D3=RGB, D4=flags) */
static IPTR thunk_gfx_ObtainPen_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct ColorMap *cm = THUNK_PTR(0);
    ULONG n = THUNK_D(0);
    ULONG r = THUNK_D(1), g = THUNK_D(2), b = THUNK_D(3);
    ULONG flags = THUNK_D(4);
    if (!cm)
        return (IPTR)-1;
    LONG pen = ObtainPen(cm, n, r, g, b, flags);
    pen_obtained(ctx, cm, pen);
    return (IPTR)pen;
}

/* struct bltnode in guest memory has 32-bit pointers and word alignment. */
enum { BLIT_NEXT = 0, BLIT_FUNCTION = 4, BLIT_STATUS = 8, BLIT_CLEANUP = 14, BLIT_NODE_SIZE = 18 };

struct M68KBlitWaiter
{
    struct M68KBlitWaiter *next;
    struct Task *task;
};

static void blit_release_owner(struct M68KBlitter *blt)
{
    blt->owner = NULL;
    if (blt->wait_head)
        Signal(blt->wait_head->task, SIGF_M68KEMU);
}

void m68k_blitter_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{
    struct M68KBlitter *blt = &ctx->chipset.blitter;

    if (blt->owner == task)
        blit_release_owner(blt);
}

static BOOL blit_node_valid(struct M68KEmuContext *ctx, ULONG addr)
{
    return !(addr & 1) && m68k_in_mem(ctx, addr, BLIT_NODE_SIZE) &&
           !m68k_chipset_mapped(addr) && !m68k_chipset_mapped(addr + BLIT_NODE_SIZE - 1);
}

static BOOL blit_enqueue(struct M68KEmuContext *ctx, struct M68KBlitQueue *queue,
                         ULONG guest, ULONG graphics)
{
    struct M68KBlitQueue list = { NULL, NULL };
    ULONG slow = guest;
    BOOL advance_slow = FALSE;

    for (; guest; guest = m68k_read32(ctx, guest + BLIT_NEXT))
    {
        struct M68KBlitNode *node;

        /* Reject a cyclic list before exposing any of it to callbacks. */
        if (!blit_node_valid(ctx, guest) || (list.head && guest == slow))
            goto invalid;
        node = AllocVec(sizeof(*node), MEMF_ANY | MEMF_CLEAR);
        if (!node)
            goto invalid;
        node->guest = guest;
        node->graphics = graphics;
        if (list.tail)
            list.tail->next = node;
        else
            list.head = node;
        list.tail = node;
        if (advance_slow)
            slow = m68k_read32(ctx, slow + BLIT_NEXT);
        advance_slow = !advance_slow;
    }
    if (!list.head)
        return FALSE;
    if (queue->tail)
        queue->tail->next = list.head;
    else
        queue->head = list.head;
    queue->tail = list.tail;
    return TRUE;

invalid:
    m68k_blitter_free_nodes(list.head);
    return FALSE;
}

static BOOL blit_call_node(struct M68KEmuContext *ctx, void *cpu, ULONG graphics,
                           ULONG node, ULONG offset)
{
    ULONG code;
    ULONG regs[15] = {0};

    if (ctx->eng_active && ctx->eng_caller != FindTask(NULL) && !m68k_eng_wait_idle(ctx))
        return FALSE;
    code = m68k_read32(ctx, node + offset);
    if ((code & 1) || !m68k_in_mem(ctx, code, 4) ||
        m68k_chipset_mapped(code) || m68k_chipset_mapped(code + 3))
        return FALSE;
    regs[8] = M68KEMU_CUSTOM_BASE;
    regs[9] = node;
    regs[14] = graphics;
    return M68KEmu_CallBlitNode(ctx, cpu, code, regs);
}

static void blit_wait_idle(struct M68KEmuContext *ctx)
{
    /* A busy blit can only be waiting for DMA to be enabled by another task. */
    while (ctx->chipset.blitter.busy && !ctx->faulted && !m68k_task_removed(ctx))
        m68k_delay_ticks(ctx, 1);
}

static void blit_drain(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KBlitter *blt = &ctx->chipset.blitter;

    if (blt->owner || (!blt->queue[0].head && !blt->queue[1].head))
        return;
    blt->owner = FindTask(NULL);
    blt->draining = TRUE;
    while (!ctx->faulted && !m68k_task_removed(ctx))
    {
        /* Beam-synchronized work goes first. There is no beam deadline in
           the synchronous model. Finish a continuing node before advancing. */
        struct M68KBlitQueue *queue = &blt->queue[blt->queue[1].head != NULL];
        struct M68KBlitNode *node = queue->head;
        if (!node)
            break;
        queue->head = node->next;
        if (!queue->head)
            queue->tail = NULL;
        if (blit_node_valid(ctx, node->guest))
        {
            BOOL again;
            blit_wait_idle(ctx);
            do
            {
                again = !ctx->faulted &&
                    blit_call_node(ctx, cpu, node->graphics, node->guest, BLIT_FUNCTION);
                blit_wait_idle(ctx);
            } while (again && !ctx->faulted);
            if (!ctx->faulted && (ctx->mem[node->guest + BLIT_STATUS] & CLEANUP))
                blit_call_node(ctx, cpu, node->graphics, node->guest, BLIT_CLEANUP);
        }
        FreeVec(node);
    }
    blt->draining = FALSE;
    blit_release_owner(blt);
}

static void blit_withdraw(struct M68KBlitter *blt, struct M68KBlitWaiter *waiter)
{
    struct M68KBlitWaiter **at = &blt->wait_head, *prev = NULL;

    while (*at != waiter)
    {
        prev = *at;
        at = &prev->next;
    }
    *at = waiter->next;
    if (blt->wait_tail == waiter)
        blt->wait_tail = prev;
    if (!blt->owner && !prev)
        blit_release_owner(blt);
}

static IPTR thunk_gfx_OwnBlitter(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KBlitter *blt = &ctx->chipset.blitter;
    struct Task *me = FindTask(NULL);

    if (blt->owner == me)
        return THUNK_D(0);
    if (blt->owner || blt->wait_head)
    {
        struct M68KBlitWaiter waiter = { NULL, me };
        if (blt->wait_tail)
            blt->wait_tail->next = &waiter;
        else
            blt->wait_head = &waiter;
        blt->wait_tail = &waiter;
        while (!m68k_task_removed(ctx) && (blt->owner || blt->wait_head != &waiter))
        {
            m68k_gil_release_wait(ctx);
            Wait(SIGF_M68KEMU);
            m68k_gil_obtain(ctx);
        }
        if (m68k_task_removed(ctx))
        {
            blit_withdraw(blt, &waiter);
            return THUNK_D(0);
        }
        blt->wait_head = waiter.next;
        if (!blt->wait_head)
            blt->wait_tail = NULL;
    }
    blit_drain(ctx, cpu);
    if (!m68k_task_removed(ctx))
        blt->owner = me;
    return THUNK_D(0);
}

static IPTR thunk_gfx_DisownBlitter(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KBlitter *blt = &ctx->chipset.blitter;

    if (blt->owner == FindTask(NULL) && !blt->draining)
    {
        blt->owner = NULL;
        if (blt->queue[0].head || blt->queue[1].head)
            blit_drain(ctx, cpu);
        else
            blit_release_owner(blt);
    }
    return THUNK_D(0);
}

static IPTR thunk_gfx_WaitBlit(struct M68KEmuContext *ctx, void *cpu)
{
    blit_drain(ctx, cpu);
    blit_wait_idle(ctx);
    return THUNK_D(0);
}

static IPTR thunk_gfx_QBlit(struct M68KEmuContext *ctx, void *cpu)
{
    if (blit_enqueue(ctx, &ctx->chipset.blitter.queue[0], THUNK_A(1), THUNK_A(6)))
        blit_drain(ctx, cpu);
    return THUNK_D(0);
}

static IPTR thunk_gfx_QBSBlit(struct M68KEmuContext *ctx, void *cpu)
{
    if (blit_enqueue(ctx, &ctx->chipset.blitter.queue[1], THUNK_A(1), THUNK_A(6)))
        blit_drain(ctx, cpu);
    return THUNK_D(0);
}

/* -120: InitGels(A0=head, A1=tail, A2=GelsInfo) */
static IPTR thunk_gfx_InitGels_m(struct M68KEmuContext *ctx, void *cpu)
{
    enum { vsprite_size = 60, gelsinfo_size = 38 };
    ULONG head = THUNK_A(0), tail = THUNK_A(1), info = THUNK_A(2);
    ULONG collision;

    if (((head | tail | info) & 1) ||
        !m68k_in_mem(ctx, head, vsprite_size) ||
        !m68k_in_mem(ctx, tail, vsprite_size) ||
        !m68k_in_mem(ctx, info, gelsinfo_size))
        return 0;

    if ((head < tail + vsprite_size && tail < head + vsprite_size) ||
        (head < info + gelsinfo_size && info < head + vsprite_size) ||
        (tail < info + gelsinfo_size && info < tail + vsprite_size))
        return 0;

    /* Reject protected low addresses up front to avoid partial writes. */
    if (ctx->low_guard && (head < 0x400 || tail < 0x400 || info < 0x400))
        return 0;

    collision = m68k_read32(ctx, info + 18);

    /* 68k VSprite: next, previous, draw path, clear path, old and new Y/X. */
    m68k_write32(ctx, head, tail);
    m68k_write32(ctx, head + 4, 0);
    m68k_write32(ctx, head + 8, 0);
    m68k_write32(ctx, head + 12, tail);
    m68k_write16(ctx, head + 16, 0x8000);
    m68k_write16(ctx, head + 18, 0x8000);
    m68k_write16(ctx, head + 22, 0x8000);
    m68k_write16(ctx, head + 24, 0x8000);

    m68k_write32(ctx, tail, 0);
    m68k_write32(ctx, tail + 4, head);
    m68k_write32(ctx, tail + 8, 0);
    m68k_write16(ctx, tail + 16, 0x7fff);
    m68k_write16(ctx, tail + 18, 0x7fff);
    m68k_write16(ctx, tail + 22, 0x7fff);
    m68k_write16(ctx, tail + 24, 0x7fff);

    m68k_write32(ctx, info + 2, head);
    m68k_write32(ctx, info + 6, tail);
    if (!(collision & 1) && m68k_in_mem(ctx, collision, 4) &&
        (!ctx->low_guard || collision >= 0x400))
        m68k_write32(ctx, collision, 0);

    return 0;
}

/* 68k GELS lists have no native bridge, so nothing is drawn. Keep native
   graphics from reading the 68k bytes as its own structures. */
static IPTR thunk_gfx_GelsNoOp(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return FALSE; /* GetGBuffers result. */
}

/* The registration is one global slot that Intuition uses. A program
   can neither install its own function there nor clear it. */
static IPTR thunk_gfx_SetDisplayDriverCallback_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

/* The private rendering functions pass native bitmap and GC objects. */
static IPTR thunk_gfx_DoRenderFunc_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

static IPTR thunk_gfx_DoPixelFunc_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return (IPTR)-1;
}

const struct M68KThunkEntry m68kemu_thunks_graphics_manual[] = {
    { 648, thunk_gfx_SetDisplayDriverCallback_m },
    { 1194, thunk_gfx_DoRenderFunc_m },
    { 1200, thunk_gfx_DoPixelFunc_m },
    { 228, thunk_gfx_WaitBlit },
    { 276, thunk_gfx_QBlit },
    { 294, thunk_gfx_QBSBlit },
    { 456, thunk_gfx_OwnBlitter },
    { 462, thunk_gfx_DisownBlitter },
    { 96,  thunk_gfx_GelsNoOp }, /* AddBob */
    { 102, thunk_gfx_GelsNoOp }, /* AddVSprite */
    { 108, thunk_gfx_GelsNoOp }, /* DoCollision */
    { 114, thunk_gfx_GelsNoOp }, /* DrawGList */
    { 120, thunk_gfx_InitGels_m },
    { 126, thunk_gfx_GelsNoOp }, /* InitMasks */
    { 132, thunk_gfx_GelsNoOp }, /* RemIBob */
    { 138, thunk_gfx_GelsNoOp }, /* RemVSprite */
    { 144, thunk_gfx_GelsNoOp }, /* SetCollision */
    { 150, thunk_gfx_GelsNoOp }, /* SortGList */
    { 156, thunk_gfx_GelsNoOp }, /* AddAnimOb */
    { 162, thunk_gfx_GelsNoOp }, /* Animate */
    { 168, thunk_gfx_GelsNoOp }, /* GetGBuffers */
    { 174, thunk_gfx_GelsNoOp }, /* InitGMasks */
    { 600, thunk_gfx_GelsNoOp }, /* FreeGBuffers */
    { 270, thunk_gfx_WaitTOF_m },
    { 30, thunk_gfx_BltBitMap_m },
    { 678, thunk_gfx_BitMapScale_m },
    { 282, thunk_gfx_InitArea_m },
    { 468, thunk_gfx_InitTmpRas_m },
    { 186, thunk_gfx_AreaEllipse_m },
    { 252, thunk_gfx_AreaMove_m },
    { 258, thunk_gfx_AreaDraw_m },
    { 264, thunk_gfx_AreaEnd_m },
    { 330, thunk_gfx_Flood_m },
    { 708, thunk_gfx_VideoControl_m },
    { 792, thunk_graphics_GetVPModeID_checked },
    { 942, thunk_gfx_ChangeVPBitMap_m },
    { 726, thunk_graphics_FindDisplayInfo_h },
    { 756, thunk_graphics_GetDisplayInfoData_m },
    { 72,  thunk_gfx_OpenFont },
    { 804, thunk_gfx_WeighTAMatch },
    { 474, thunk_gfx_AskFont },
    { 690, thunk_gfx_TextExtent_m },
    { 696, thunk_gfx_TextFit_m },
    { 762, thunk_gfx_FontExtent_m },
    { 192, thunk_gfx_LoadRGB4 },
    { 888, thunk_gfx_SetChipRev_m },
    { 900, thunk_gfx_GetRGB32 },
    { 840, thunk_gfx_ObtainBestPenA_m },
    { 948, thunk_gfx_ReleasePen_m },
    { 954, thunk_gfx_ObtainPen_m },
    { 576, thunk_gfx_FreeColorMap_m },
    { 960, thunk_gfx_GetBitMapAttr_m },
    { 1206, thunk_gfx_UpdateBitMap_m },
    { 336, thunk_gfx_PolyDraw_m },
    { 510, thunk_gfx_OrRectRegion_m },
    { 504, thunk_gfx_AndRectRegion_m },
    { 522, thunk_gfx_ClearRectRegion_m },
    { 558, thunk_gfx_XorRectRegion_m },
    { 552, thunk_gfx_ClipBlit_m },
    { 606, thunk_gfx_BltBitMapRastPort_m },
    { 636, thunk_gfx_BltMaskBitMapRastPort_m },
    { 198, thunk_gfx_InitRastPort_m },
    { 390, thunk_gfx_InitBitMap_m },
    { 492, thunk_gfx_AllocRaster_m },
    { 498, thunk_gfx_FreeRaster_m },
    { 36,  thunk_gfx_BltTemplate_m },
    { 918, thunk_gfx_AllocBitMap_m },
    { 924, thunk_gfx_FreeBitMap_m },
    { 1020, thunk_gfx_AllocSpriteDataA_m },
    { 882, thunk_gfx_LoadRGB32 },
    { 240, thunk_gfx_Move },
    { 60,  thunk_gfx_Text },
    { 342, thunk_gfx_SetAPen },
    { 348, thunk_gfx_SetBPen },
    { 354, thunk_gfx_SetDrMd },
    { 306, thunk_gfx_RectFill },
    { 312, thunk_gfx_BltPattern_m },
    { 246, thunk_gfx_Draw },
    { 54,  thunk_gfx_TextLength },
    { 66,  thunk_gfx_SetFont },
    { 894, thunk_gfx_SetABPenDrMd },
    { 396, thunk_gfx_ScrollRaster },
    { 0, NULL }
};
const ULONG m68kemu_thunks_graphics_manual_count = sizeof(m68kemu_thunks_graphics_manual) / sizeof(m68kemu_thunks_graphics_manual[0]);



/* ── cybergraphics.library manual thunks ────────────────────────── */

/* Generated thunks also accept native pointer handles. Keep those
   while translating RastPorts stored in 68k memory. */
static struct RastPort *cgx_rastport_in(struct M68KEmuContext *ctx, ULONG rp)
{
    if (rp >= M68KEMU_HANDLE_BASE)
        return m68k_to_host_or_shadow(ctx, rp);
    return resolve_rp(ctx, rp);
}

/* -90: ScalePixelArray(A0=srcRect, D0=SrcW, D1=SrcH, D2=SrcMod, A1=RastPort, D3=DestX, D4=DestY, D5=DestW, D6=DestH, D7=SrcFormat) */
static IPTR thunk_cybergraphics_ScalePixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR src = THUNK_PTR(0);
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!src || !rp)
        return 0;
    return (IPTR)ScalePixelArray(src, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1), (UWORD)THUNK_D(2),
                                 rp, (UWORD)THUNK_D(3), (UWORD)THUNK_D(4),
                                 (UWORD)THUNK_D(5), (UWORD)THUNK_D(6), (UBYTE)THUNK_D(7));
}

/* -108: ReadRGBPixel(A1=rp, D0=x, D1=y) */
static IPTR thunk_cybergraphics_ReadRGBPixel_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!rp)
        return 0;
    return (IPTR)ReadRGBPixel(rp, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1));
}

/* -114: WriteRGBPixel(A1=rp, D0=x, D1=y, D2=pixel) */
static IPTR thunk_cybergraphics_WriteRGBPixel_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!rp)
        return 0;
    return (IPTR)WriteRGBPixel(rp, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1), THUNK_D(2));
}

/* -120: ReadPixelArray(A0=dst, D0=destx, D1=desty, D2=dstmod, A1=rp, D3=srcx, D4=srcy, D5=width, D6=height, D7=dstformat) */
static IPTR thunk_cybergraphics_ReadPixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR dst = THUNK_PTR(0);
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!dst || !rp)
        return 0;
    return (IPTR)ReadPixelArray(dst, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1), (UWORD)THUNK_D(2),
                                rp, (UWORD)THUNK_D(3), (UWORD)THUNK_D(4),
                                (UWORD)THUNK_D(5), (UWORD)THUNK_D(6), (UBYTE)THUNK_D(7));
}

/* -126: WritePixelArray(A0=src, D0=srcx, D1=srcy, D2=srcmod, A1=rp, D3=destx, D4=desty, D5=width, D6=height, D7=srcformat) */
static IPTR thunk_cybergraphics_WritePixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR src = THUNK_PTR(0);
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!src || !rp)
        return 0;
    return (IPTR)WritePixelArray(src, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1), (UWORD)THUNK_D(2),
                                 rp, (UWORD)THUNK_D(3), (UWORD)THUNK_D(4),
                                 (UWORD)THUNK_D(5), (UWORD)THUNK_D(6), (UBYTE)THUNK_D(7));
}

/* -132: MovePixelArray(D0=SrcX, D1=SrcY, A1=RastPort, D2=DstX, D3=DstY, D4=SizeX, D5=SizeY) */
static IPTR thunk_cybergraphics_MovePixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!rp)
        return 0;
    return (IPTR)MovePixelArray((UWORD)THUNK_D(0), (UWORD)THUNK_D(1), rp,
                                (UWORD)THUNK_D(2), (UWORD)THUNK_D(3),
                                (UWORD)THUNK_D(4), (UWORD)THUNK_D(5));
}

/* -144: InvertPixelArray(A1=rp, D0=destx, D1=desty, D2=width, D3=height) */
static IPTR thunk_cybergraphics_InvertPixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!rp)
        return 0;
    return (IPTR)InvertPixelArray(rp, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1),
                                  (UWORD)THUNK_D(2), (UWORD)THUNK_D(3));
}

/* -150: FillPixelArray(A1=rp, D0=destx, D1=desty, D2=width, D3=height, D4=pixel) */
static IPTR thunk_cybergraphics_FillPixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!rp)
        return 0;
    return (IPTR)FillPixelArray(rp, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1),
                                (UWORD)THUNK_D(2), (UWORD)THUNK_D(3), THUNK_D(4));
}

/* -186: ExtractColor(A0=RastPort, A1=SingleMap, D0=Colour, D1=sX, D2=sY, D3=Width, D4=Height) */
static IPTR thunk_cybergraphics_ExtractColor_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(0));
    struct BitMap scratch, *bm = m68k_bitmap_in(ctx, THUNK_A(1), &scratch);

    if (!rp || !bm)
        return 0;
    return (IPTR)ExtractColor(rp, bm, THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3), THUNK_D(4));
}

/* -198: WriteLUTPixelArray(A0=srcRect, D0=SrcX, D1=SrcY, D2=SrcMod, A1=rp, A2=CTable, D3=DestX, D4=DestY, D5=SizeX, D6=SizeY, D7=CTabFormat) */
static IPTR thunk_cybergraphics_WriteLUTPixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR src = THUNK_PTR(0);
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));
    ULONG mctab = THUNK_A(2);
    UBYTE fmt = (UBYTE)THUNK_D(7);
    ULONG ctab[256] = { 0 };
    APTR table;

    if (!src || !rp || !mctab)
        return 0;
    if (fmt == CTABFMT_XRGB8 && mctab < M68KEMU_HANDLE_BASE &&
        !shadow_lookup(ctx, mctab))
    {
        ULONG entries;

        if (!m68k_in_mem(ctx, mctab, sizeof(ctab[0])))
            return 0;
        entries = (ctx->mem_size - mctab) / sizeof(ctab[0]);
        if (entries > sizeof(ctab) / sizeof(ctab[0]))
            entries = sizeof(ctab) / sizeof(ctab[0]);
        for (ULONG i = 0; i < entries; i++)
            ctab[i] = m68k_read32(ctx, mctab + i * sizeof(ctab[0]));
        table = ctab;
    }
    else
        table = THUNK_PTR(2);
    if (!table)
        return 0;
    return (IPTR)WriteLUTPixelArray(src, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1), (UWORD)THUNK_D(2),
                                    rp, table, (UWORD)THUNK_D(3), (UWORD)THUNK_D(4),
                                    (UWORD)THUNK_D(5), (UWORD)THUNK_D(6), fmt);
}

/* -216: WritePixelArrayAlpha(A0=src, D0=srcx, D1=srcy, D2=srcmod, A1=rp, D3=destx, D4=desty, D5=width, D6=height, D7=globalalpha) */
static IPTR thunk_cybergraphics_WritePixelArrayAlpha_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR src = THUNK_PTR(0);
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!src || !rp)
        return 0;
    return (IPTR)WritePixelArrayAlpha(src, (UWORD)THUNK_D(0), (UWORD)THUNK_D(1), (UWORD)THUNK_D(2),
                                      rp, (UWORD)THUNK_D(3), (UWORD)THUNK_D(4),
                                      (UWORD)THUNK_D(5), (UWORD)THUNK_D(6), THUNK_D(7));
}

/* -222: BltTemplateAlpha(A0=src, D0=srcx, D1=srcmod, A1=rp, D2=destx, D3=desty, D4=width, D5=height) */
static IPTR thunk_cybergraphics_BltTemplateAlpha_m(struct M68KEmuContext *ctx, void *cpu)
{
    APTR src = THUNK_PTR(0);
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));

    if (!src || !rp)
        return 0;
    BltTemplateAlpha(src, (LONG)THUNK_D(0), (LONG)THUNK_D(1), rp,
                     (LONG)THUNK_D(2), (LONG)THUNK_D(3), (LONG)THUNK_D(4), (LONG)THUNK_D(5));
    return 0;
}

/* -228: ProcessPixelArray(A1=rp, D0=destX, D1=destY, D2=sizeX, D3=sizeY, D4=operation, D5=value, A2=taglist) */
static IPTR thunk_cybergraphics_ProcessPixelArray_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct RastPort *rp = cgx_rastport_in(ctx, THUNK_A(1));
    struct TagItem *tags;

    if (!rp)
        return 0;
    tags = m68k_to_native_taglist(ctx, THUNK_A(2));
    ProcessPixelArray(rp, THUNK_D(0), THUNK_D(1), THUNK_D(2), THUNK_D(3),
                      THUNK_D(4), (LONG)THUNK_D(5), tags);
    if (tags)
        FreeVec(tags);
    return 0;
}

/* -96: GetCyberMapAttr(A0=bitMap, D0=attribute).
   Classic CyberGraphX returns -1 for true boolean attributes. */
static IPTR thunk_cybergraphics_GetCyberMapAttr_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap scratch, *bm = m68k_bitmap_in(ctx, THUNK_A(0), &scratch);
    ULONG attr = THUNK_D(0);
    IPTR result;

    if (!bm)
        return 0;
    result = GetCyberMapAttr(bm, attr);
    if (result && (attr == CYBRMATTR_ISCYBERGFX || attr == CYBRMATTR_ISLINEARMEM))
        return (ULONG)-1;
    return result;
}

struct CgxLockCell
{
    ULONG addr;
    union { ULONG scalar; IPTR *base; } native;
};

/* Keep the result addresses as program values during tag list conversion. */
static BOOL cgx_lock_result_tag(ULONG tag)
{
    return tag >= LBMI_WIDTH && tag <= LBMI_BASEADDRESS;
}

static struct CgxLockCell *cgx_lock_cells_in(struct M68KEmuContext *ctx, struct TagItem *tags)
{
    ULONG count = 0;
    while (tags[count].ti_Tag != TAG_DONE)
        count++;

    struct CgxLockCell *cells = AllocVec((count + 1) * sizeof(*cells), MEMF_CLEAR);
    if (!cells)
        return NULL;
    for (ULONG i = 0; i < count; i++)
    {
        if (!cgx_lock_result_tag(tags[i].ti_Tag))
            continue;
        ULONG addr = (ULONG)tags[i].ti_Data;
        if (!m68k_in_mem(ctx, addr, 4) || !m68k_write_allowed(ctx, addr))
        {
            FreeVec(cells);
            return NULL;
        }
        cells[i].addr = addr;
        tags[i].ti_Data = (tags[i].ti_Tag == LBMI_BASEADDRESS)
            ? (IPTR)&cells[i].native.base : (IPTR)&cells[i].native.scalar;
    }
    return cells;
}

/* A handle can name a native object at a thunk boundary, but only a
   containment offset can give the program direct access to the pixels. */
static BOOL cgx_lock_cells_resolve(struct M68KEmuContext *ctx, const struct TagItem *tags,
                                  struct CgxLockCell *cells)
{
    for (ULONG i = 0; tags[i].ti_Tag != TAG_DONE; i++)
    {
        if (tags[i].ti_Tag != LBMI_BASEADDRESS)
            continue;
        IPTR offset = (IPTR)cells[i].native.base - (IPTR)ctx->mem;
        if (!offset || offset >= ctx->mem_size || m68k_chipset_mapped((ULONG)offset) ||
            m68k_guest_write_guarded(ctx, (ULONG)offset, 1))
            return FALSE;
        cells[i].native.scalar = (ULONG)offset;
    }
    return TRUE;
}

/* -168: LockBitMapTagList(A0=bitmap, A1=tags) -> D0=opaque lock handle */
static IPTR thunk_cybergraphics_LockBitMapTagList_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct BitMap *bm = m68k_bitmap_in(ctx, THUNK_A(0), NULL);
    ULONG mtags = THUNK_A(1), result = 0;
    struct TagItem *tags = NULL;
    struct CgxLockCell *cells = NULL;

    if (!bm)
        return 0;
    if (mtags)
    {
        tags = m68k_to_native_taglist_typed(ctx, mtags, cgx_lock_result_tag);
        if (!tags)
            return 0;
        cells = cgx_lock_cells_in(ctx, tags);
        if (!cells)
            goto done;
    }

    APTR handle = LockBitMapTagList(bm, tags);
    if (!handle)
        goto done;
    if (!tags || cgx_lock_cells_resolve(ctx, tags, cells))
        result = m68k_native_out(ctx, handle);
    if (!result)
        UnLockBitMap(handle);
    else if (tags)
        for (ULONG i = 0; tags[i].ti_Tag != TAG_DONE; i++)
            if (cells[i].addr)
                m68k_write32(ctx, cells[i].addr, cells[i].native.scalar);

done:
    if (cells)
        FreeVec(cells);
    if (tags)
        FreeVec(tags);
    return result;
}

static IPTR thunk_cybergraphics_DoCDrawMethodTagList_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx;
    (void)cpu;
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_cybergraphics_manual[] = {
    { 90,  thunk_cybergraphics_ScalePixelArray_m },
    { 96,  thunk_cybergraphics_GetCyberMapAttr_m },
    { 108, thunk_cybergraphics_ReadRGBPixel_m },
    { 114, thunk_cybergraphics_WriteRGBPixel_m },
    { 120, thunk_cybergraphics_ReadPixelArray_m },
    { 126, thunk_cybergraphics_WritePixelArray_m },
    { 132, thunk_cybergraphics_MovePixelArray_m },
    { 144, thunk_cybergraphics_InvertPixelArray_m },
    { 150, thunk_cybergraphics_FillPixelArray_m },
    { 156, thunk_cybergraphics_DoCDrawMethodTagList_m },
    { 168, thunk_cybergraphics_LockBitMapTagList_m },
    { 186, thunk_cybergraphics_ExtractColor_m },
    { 198, thunk_cybergraphics_WriteLUTPixelArray_m },
    { 216, thunk_cybergraphics_WritePixelArrayAlpha_m },
    { 222, thunk_cybergraphics_BltTemplateAlpha_m },
    { 228, thunk_cybergraphics_ProcessPixelArray_m },
    { 0, NULL }
};
const ULONG m68kemu_thunks_cybergraphics_manual_count = sizeof(m68kemu_thunks_cybergraphics_manual) / sizeof(m68kemu_thunks_cybergraphics_manual[0]);

/* A screen shown from the program's own BitMap: the words of its planes
   that changed since the last call, whoever wrote them (the CPU, or native
   graphics drawing straight into program memory), go to the native screen
   in runs. Unchanged words are left alone, so what Intuition drew on the
   screen stays. A row whose planes all match the copy costs one compare per
   plane: 320x200 in 8 planes is 64000 bytes. */
void m68k_screen_bitmap_flush(struct M68KEmuContext *ctx)
{
    struct Screen *scr = (struct Screen *)ctx->cbm_screen;
    ULONG wpr, y, w, p;
    UBYTE *copy, *pens;

    if (!scr || !ctx->cbm_copy)
        return;
    wpr = (ctx->cbm_width + 15) / 16;
    copy = ctx->mem + ctx->cbm_copy;
    pens = copy + ctx->cbm_depth * ctx->cbm_height * wpr * 2;
    for (y = 0; y < ctx->cbm_height && y < (ULONG)scr->Height; y++)
    {
        for (p = 0; p < ctx->cbm_depth; p++)
            if (memcmp(ctx->mem + ctx->cbm_planes[p] + y * ctx->cbm_bpr,
                       copy + (p * ctx->cbm_height + y) * wpr * 2, wpr * 2))
                break;
        if (p == ctx->cbm_depth)
            continue;
        for (w = 0; w < wpr; w++)
        {
            ULONG first = w;
            for (; w < wpr; w++)
            {
                BOOL changed = FALSE;
                for (p = 0; p < ctx->cbm_depth; p++)
                {
                    UBYTE *s = ctx->mem + ctx->cbm_planes[p] + y * ctx->cbm_bpr + 2 * w;
                    UBYTE *c = copy + (p * ctx->cbm_height + y) * wpr * 2 + 2 * w;
                    if (s[0] != c[0] || s[1] != c[1])
                    {
                        c[0] = s[0]; c[1] = s[1];
                        changed = TRUE;
                    }
                }
                if (!changed)
                    break;
            }
            ULONG x = first * 16;
            ULONG n = (w - first) * 16;
            if (x + n > ctx->cbm_width) n = ctx->cbm_width - x;
            if (x + n > (ULONG)scr->Width) n = x < (ULONG)scr->Width ? (ULONG)scr->Width - x : 0;
            if (!n)
                continue;
            for (ULONG i = 0; i < n; i++)
            {
                UBYTE pen = 0;
                for (p = 0; p < ctx->cbm_depth; p++)
                    if (copy[(p * ctx->cbm_height + y) * wpr * 2 + ((x + i) >> 3)] & (0x80 >> ((x + i) & 7)))
                        pen |= (UBYTE)(1 << p);
                pens[i] = pen;
            }
            WriteChunkyPixels(&scr->RastPort, x, y, x + n - 1, y, pens, n);
        }
    }
}

/* A write into the program's bitplanes: recompose the touched pixels from
   all planes and put them on the native screen. nbytes is 1 or 2. */
void m68k_planar_touch(struct M68KEmuContext *ctx, ULONG addr, ULONG nbytes)
{
    ULONG off, o, y, xbyte, x, n, i, p;
    UBYTE pens[16];
    struct Screen *scr = (struct Screen *)ctx->plane_screen;

    if (!scr || addr < ctx->plane_base || addr >= ctx->plane_base + ctx->plane_size * ctx->plane_depth)
        return;
    off = addr - ctx->plane_base;
    o = off % ctx->plane_size;
    y = o / ctx->plane_bpr;
    xbyte = o % ctx->plane_bpr;
    if (nbytes == 2 && (xbyte & 1))              /* odd-aligned word: two bytes, same row */
        nbytes = 1;
    x = xbyte * 8;
    n = nbytes * 8;
    if (y >= ctx->plane_rows || x + n > ctx->plane_bpr * 8)
        return;
    for (i = 0; i < n; i++)
    {
        UBYTE pen = 0;
        for (p = 0; p < ctx->plane_depth; p++)
        {
            UBYTE b = ctx->mem[ctx->plane_base + p * ctx->plane_size + y * ctx->plane_bpr + xbyte + (i >> 3)];
            if (b & (0x80 >> (i & 7)))
                pen |= (UBYTE)(1 << p);
        }
        pens[i] = pen;
    }
    WriteChunkyPixels(&scr->RastPort, x, y, x + n - 1, y, pens, n);
}

/* -- iffparse.library manual thunks --
   The program stores its stream in iff_Stream and reads iff_Flags and
   iff_Depth. AllocIFF gives it a 68k IFFHandle tied to a native one. */
extern const struct M68KThunkEntry m68kemu_thunks_iffparse_gen[];

enum IFFStreamKind { IFF_STREAM_NONE, IFF_STREAM_DOS, IFF_STREAM_CLIP };

static UWORD iff_shadow_index(struct M68KEmuContext *ctx, ULONG m, const char *name)
{
    const struct M68KStructLayout *l = shadow_find_layout(name);

    for (UWORD i = 0; l && m && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m && ctx->shadow_map[i].type == l->shadow_type)
            return i;
    return ctx->num_shadows;
}

static ULONG iff_handle_slot(ULONG h)
{
    ULONG off = h - M68KEMU_HANDLE_BASE;

    return off < M68KEMU_MAX_HANDLES * 4 && !(off & 3) ? off / 4 : M68KEMU_MAX_HANDLES;
}

static BPTR iff_handle_in(struct M68KEmuContext *ctx, ULONG h)
{
    return iff_handle_slot(h) < M68KEMU_MAX_HANDLES ? m68k_bptr_in(ctx, h) : BNULL;
}

/* the mapping record of an Open() FileHandle the program holds, or NULL */
static struct M68KFileHandle *iff_file(struct M68KEmuContext *ctx, ULONG h)
{
    for (struct M68KFileHandle *file = ctx->files; h && file; file = file->next)
        if ((file->guest >> 2) == h)
            return file;
    return NULL;
}

/* what tells the stream bound at OpenIFF from a later one with the same
   value and native address: the token of an Open() FileHandle, otherwise
   the release count of the handle slot */
static ULONG iff_stream_mark(struct M68KEmuContext *ctx, ULONG h)
{
    struct M68KFileHandle *file = iff_file(ctx, h);

    if (file)
        return file->token;
    return iff_handle_slot(h) < M68KEMU_MAX_HANDLES ? ctx->handle_releases[iff_handle_slot(h)] : 0;
}

static BPTR iff_stream_in(struct M68KEmuContext *ctx, ULONG h, enum IFFStreamKind kind)
{
    struct M68KFileHandle *file = kind == IFF_STREAM_DOS ? iff_file(ctx, h) : NULL;
    BPTR stream;

    if (file)
        return file->native;
    if (!(stream = iff_handle_in(ctx, h)))
        return BNULL;
    if (kind == IFF_STREAM_CLIP)
    {
        UWORD i = iff_shadow_index(ctx, h, "ClipboardHandle");

        return i < ctx->num_shadows && ctx->shadow_map[i].native_ptr == BADDR(stream) ? stream : BNULL;
    }
    if (kind == IFF_STREAM_DOS && !ctx->handle_lock[iff_handle_slot(h)])
    {
        struct FileHandle *fh = BADDR(stream);
        IPTR addr = (IPTR)fh;
        SIPTR magic;

        /* DOS puts this signature in every allocated file handle. The
           table can also hold locks and other native objects. */
        if (!(addr & (sizeof(IPTR) - 1)) && addr <= ~(IPTR)0 - (sizeof(*fh) - 1) &&
            TypeOfMem(fh) && TypeOfMem((APTR)(addr + sizeof(*fh) - 1)))
        {
            memcpy(&magic, (const UBYTE *)fh + offsetof(struct FileHandle, fh_Func2), sizeof(magic));
            if (magic == (SIPTR)MAKE_ID('F', 'h', 'n', 'd'))
                return stream;
        }
    }
    return BNULL;
}

static BOOL iff_open_stream_live(struct M68KEmuContext *ctx, UWORD i)
{
    ULONG h = ctx->shadow_map[i].stream_handle[1];
    BPTR stream = ctx->shadow_map[i].stream_native[1];
    struct M68KFileHandle *file = iff_file(ctx, h);

    if (file)
        return stream && file->native == stream && file->token == ctx->shadow_map[i].stream_handle[2];
    return stream && iff_handle_in(ctx, h) == stream &&
        ctx->handle_releases[iff_handle_slot(h)] == ctx->shadow_map[i].stream_handle[2];
}

/* Keep the stream that OpenIFF bound until CloseIFF. A buffer stream can
   temporarily occupy native iff_Stream while writing an unknown-size chunk. */
static struct IFFHandle *iff_in(struct M68KEmuContext *ctx, ULONG m)
{
    UWORD i = iff_shadow_index(ctx, m, "IFFHandle");
    struct IFFHandle *iff;
    ULONG h;
    BPTR stream;

    if (i == ctx->num_shadows)
        return NULL;
    iff = ctx->shadow_map[i].native_ptr;
    if (ctx->shadow_map[i].stream_native[1])
        return iff_open_stream_live(ctx, i) ? iff : NULL;
    h = m68k_read32(ctx, m);
    stream = iff_stream_in(ctx, h, ctx->shadow_map[i].streams_valid);
    if (ctx->shadow_map[i].streams_valid == IFF_STREAM_DOS)
    {
        ULONG seek = IFFF_FSEEK | IFFF_RSEEK;

        iff->iff_Flags = (iff->iff_Flags & ~seek) | (m68k_read32(ctx, m + 4) & seek);
    }
    iff->iff_Stream = ctx->shadow_map[i].streams_valid == IFF_STREAM_CLIP ?
        (IPTR)BADDR(stream) : (IPTR)stream;
    ctx->shadow_map[i].stream_handle[0] = h;
    ctx->shadow_map[i].stream_native[0] = stream;
    return iff;
}

static void iff_out(struct M68KEmuContext *ctx, ULONG m, struct IFFHandle *iff)
{
    m68k_write32(ctx, m + 4, iff->iff_Flags);
    m68k_write32(ctx, m + 8, (ULONG)iff->iff_Depth);
}

/* 68k copies of the records the program reads: ContextNode, StoredProperty
   and the CollectionItem chain. Each is a block in the program's memory
   with a shadow entry for the native record; the entry keeps the program's
   IFFHandle, the type and id the record was found by and the size of the
   block. Lookups update copies, and parser and data calls update context
   nodes already held by the program.
   It goes when its native record may be gone: after ParseIFF and PopChunk
   when the record can no longer be found from the handle, at CloseIFF and
   FreeIFF in any case. A block given out again is not taken for the old
   copy. */
#define IFFREC_OWNER(i) (ctx->shadow_map[i].stream_handle[0])
#define IFFREC_TYPE(i)  (ctx->shadow_map[i].stream_handle[1])
#define IFFREC_ID(i)    (ctx->shadow_map[i].stream_handle[2])
#define IFFREC_SIZE(i)  (ctx->shadow_map[i].stream_native[0])

static void iff_rec_free(struct M68KEmuContext *ctx, UWORD i)
{
    ULONG m = ctx->shadow_map[i].m68k_addr, size = (ULONG)(IPTR)IFFREC_SIZE(i);

    shadow_remove(ctx, m);
    M68KEmu_HeapFree(ctx, m, size);
}

/* the copy of native for the program's IFFHandle miff, size bytes, made
   again when the size changed */
static ULONG iff_rec(struct M68KEmuContext *ctx, ULONG miff, APTR native, UWORD type,
                     ULONG size, ULONG ftype, ULONG fid)
{
    ULONG m;

    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == type && ctx->shadow_map[i].native_ptr == native &&
            IFFREC_OWNER(i) == miff)
        {
            if ((ULONG)(IPTR)IFFREC_SIZE(i) == size)
            {
                IFFREC_TYPE(i) = ftype;
                IFFREC_ID(i) = fid;
                return ctx->shadow_map[i].m68k_addr;
            }
            iff_rec_free(ctx, i);
            break;
        }
    if (!(m = M68KEmu_HeapAlloc(ctx, size, MEMF_CLEAR)))
        return 0;
    if (!shadow_register(ctx, m, native, type))
    {
        M68KEmu_HeapFree(ctx, m, size);
        return 0;
    }
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m)
        {
            IFFREC_OWNER(i) = miff;
            IFFREC_TYPE(i) = ftype;
            IFFREC_ID(i) = fid;
            IFFREC_SIZE(i) = (BPTR)(IPTR)size;
            break;
        }
    return m;
}

/* the copies of the program's IFFHandle miff whose record is gone, or all */
static void iff_recs_drop(struct M68KEmuContext *ctx, ULONG miff, struct IFFHandle *iff, BOOL all)
{
    const struct M68KStructLayout *cl = shadow_find_layout("ContextNode");
    const struct M68KStructLayout *sl = shadow_find_layout("StoredProperty");
    const struct M68KStructLayout *il = shadow_find_layout("CollectionItem");
    UWORD i = 0;

    if (!cl || !sl || !il)
        return;
    while (i < ctx->num_shadows)
    {
        UWORD t = ctx->shadow_map[i].type;
        APTR n = ctx->shadow_map[i].native_ptr;
        BOOL live = FALSE;

        if ((t != cl->shadow_type && t != sl->shadow_type && t != il->shadow_type) ||
            IFFREC_OWNER(i) != miff)
        {
            i++;
            continue;
        }
        if (!all && t == cl->shadow_type)
        {
            /* a context node lives while it is on the parser's stack */
            for (struct ContextNode *cn = CurrentChunk(iff); cn && !live; cn = ParentChunk(cn))
                live = (APTR)cn == n;
        }
        else if (!all && t == sl->shadow_type)
            live = (APTR)FindProp(iff, IFFREC_TYPE(i), IFFREC_ID(i)) == n;
        else if (!all)
        {
            /* Newer items can precede this head in the native chain. */
            for (struct CollectionItem *ci = FindCollection(iff, IFFREC_TYPE(i), IFFREC_ID(i));
                 ci && !live; ci = ci->ci_Next)
                live = (APTR)ci == n;
        }
        if (live)
            i++;
        else
            iff_rec_free(ctx, i);   /* the last entry moves into slot i */
    }
}

static void iff_cn_write(struct M68KEmuContext *ctx, ULONG m, const struct ContextNode *cn)
{
    m68k_write32(ctx, m + 0, 0);
    m68k_write32(ctx, m + 4, 0);
    m68k_write32(ctx, m + 8, (ULONG)cn->cn_ID);
    m68k_write32(ctx, m + 12, (ULONG)cn->cn_Type);
    m68k_write32(ctx, m + 16, (ULONG)cn->cn_Size);
    m68k_write32(ctx, m + 20, (ULONG)cn->cn_Scan);
}

static void iff_contexts_refresh(struct M68KEmuContext *ctx, ULONG miff)
{
    const struct M68KStructLayout *l = shadow_find_layout("ContextNode");

    for (UWORD i = 0; l && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == l->shadow_type && IFFREC_OWNER(i) == miff)
            iff_cn_write(ctx, ctx->shadow_map[i].m68k_addr, ctx->shadow_map[i].native_ptr);
}

/* A stream hook that answers every command with success and touches no
   stream, for a handle whose stream the program closed before CloseIFF */
AROS_UFH3(static IPTR, iff_dead_stream,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT
    (void)hook;
    (void)object;
    (void)message;
    return 0;
    AROS_USERFUNC_EXIT
}

static struct Hook iff_dead_stream_hook = { .h_Entry = (HOOKFUNC)iff_dead_stream };

/* CloseIFF on a stream the program closed first. Native CloseIFF pops
   every context with PopChunk and then sends IFFCMD_CLEANUP to the stream
   hook; PopChunk reaches the stream only on a handle opened for writing
   (the size of a chunk of unknown size, a pad byte). InitIFF(iff, 0, hook)
   sets no flag and only replaces the stream hook, so with the hook above
   CloseIFF pops the contexts and purges their items without touching the
   closed stream. The stream's own hook and the program's flag bits go
   back afterwards; the library keeps its own bits (IFFF_RESERVED).
   A chunk of unknown size on a stream without IFFF_RSEEK is buffered by
   the library in place of iff_Stream: the pop that ends it puts back the
   stream's own hook and writes the buffer to the closed stream, and no
   library call drops the buffer short of FreeIFF. Then nothing is done
   and FALSE is returned. */
static BOOL iff_close_dead(struct M68KEmuContext *ctx, UWORD i)
{
    ULONG m = ctx->shadow_map[i].m68k_addr;
    struct IFFHandle *iff = ctx->shadow_map[i].native_ptr;
    BPTR stream = ctx->shadow_map[i].stream_native[1];
    BOOL clip = ctx->shadow_map[i].streams_valid == IFF_STREAM_CLIP;
    ULONG flags = iff->iff_Flags;

    if (iff->iff_Stream != (clip ? (IPTR)BADDR(stream) : (IPTR)stream))
        return FALSE;
    InitIFF(iff, 0, &iff_dead_stream_hook);
    CloseIFF(iff);
    if (clip)
        InitIFFasClip(iff);
    else
        InitIFFasDOS(iff);
    iff->iff_Flags = (iff->iff_Flags & IFFF_RESERVED) | (flags & ~IFFF_RESERVED);
    iff->iff_Stream = 0;
    /* The pops purge local items, which can move shadow entries. */
    if ((i = iff_shadow_index(ctx, m, "IFFHandle")) < ctx->num_shadows)
        ctx->shadow_map[i].stream_native[1] = BNULL;
    return TRUE;
}

/* the generated thunk at lvo makes the call; a handle AllocIFF did not
   give out gets IFFERR_NOMEM, as OpenIFF answers a NULL one */
static IPTR iff_around(struct M68KEmuContext *ctx, void *cpu, ULONG lvo)
{
    ULONG m = THUNK_A(0);
    struct IFFHandle *iff = iff_in(ctx, m);
    IPTR r = (IPTR)IFFERR_NOMEM;
    UWORD slot;
    ULONG stream_handle = 0;
    BPTR stream = BNULL;

    if (!iff && lvo == 48 && (slot = iff_shadow_index(ctx, m, "IFFHandle")) < ctx->num_shadows)
    {
        /* CloseIFF after the program closed the stream: see iff_close_dead */
        iff = ctx->shadow_map[slot].native_ptr;
        iff_close_dead(ctx, slot);
        iff_out(ctx, m, iff);
        iff_recs_drop(ctx, m, iff, TRUE);
        iff_contexts_refresh(ctx, m);
        return 0;
    }
    if (!iff)
        return r;
    slot = iff_shadow_index(ctx, m, "IFFHandle");
    if (lvo == 36)                    /* OpenIFF */
    {
        if (ctx->shadow_map[slot].stream_native[1])
            return (IPTR)IFFERR_NOSCOPE;
        stream_handle = ctx->shadow_map[slot].stream_handle[0];
        stream = ctx->shadow_map[slot].stream_native[0];
        if (ctx->shadow_map[slot].streams_valid != IFF_STREAM_NONE && !stream)
            return (IPTR)(THUNK_D(0) == IFFF_WRITE ? IFFERR_WRITE : IFFERR_READ);
    }
    if ((lvo == 234 || lvo == 240) && ctx->shadow_map[slot].stream_native[1])
        return 0;
    for (ULONG i = 0; m68kemu_thunks_iffparse_gen[i].thunk; i++)
        if (m68kemu_thunks_iffparse_gen[i].lvo == lvo)
        {
            r = m68kemu_thunks_iffparse_gen[i].thunk(ctx, cpu);
            break;
        }
    /* The native call can purge local items and move shadow entries. */
    slot = iff_shadow_index(ctx, m, "IFFHandle");
    if (slot < ctx->num_shadows)
    {
        if (lvo == 36 && r == 0 && stream)
        {
            ctx->shadow_map[slot].stream_handle[1] = stream_handle;
            ctx->shadow_map[slot].stream_native[1] = stream;
            ctx->shadow_map[slot].stream_handle[2] = iff_stream_mark(ctx, stream_handle);
        }
        else if (lvo == 48)
            ctx->shadow_map[slot].stream_native[1] = BNULL;
        else if (lvo == 234)
            ctx->shadow_map[slot].streams_valid = IFF_STREAM_DOS;
        else if (lvo == 240)
            ctx->shadow_map[slot].streams_valid = IFF_STREAM_CLIP;
    }
    iff_out(ctx, m, iff);
    if (lvo == 42 || lvo == 90)        /* ParseIFF, PopChunk: contexts may be gone */
        iff_recs_drop(ctx, m, iff, FALSE);
    else if (lvo == 48)                /* CloseIFF */
        iff_recs_drop(ctx, m, iff, TRUE);
    iff_contexts_refresh(ctx, m);
    return r;
}

#define IFF_AROUND(name, lvo) \
    static IPTR thunk_iffparse_##name##_m(struct M68KEmuContext *ctx, void *cpu) \
    { return iff_around(ctx, cpu, lvo); }
IFF_AROUND(OpenIFF, 36)
IFF_AROUND(ParseIFF, 42)
IFF_AROUND(CloseIFF, 48)
IFF_AROUND(PushChunk, 84)
IFF_AROUND(PopChunk, 90)
IFF_AROUND(PropChunk, 114)
IFF_AROUND(StopChunk, 126)
IFF_AROUND(CollectionChunk, 138)
IFF_AROUND(StopOnExit, 150)
IFF_AROUND(InitIFFasDOS, 234)
IFF_AROUND(InitIFFasClip, 240)

/* -60: ReadChunkBytes(A0=iff, A1=buf, D0=numBytes) */
static IPTR thunk_iffparse_ReadChunkBytes_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), buf = THUNK_A(1);
    LONG n = (LONG)THUNK_D(0), r;
    struct IFFHandle *iff = iff_in(ctx, m);

    if (!iff)
        return (IPTR)IFFERR_NOMEM;
    if (n <= 0)
        return 0;
    if (!m68k_in_mem(ctx, buf, (ULONG)n) || m68k_guest_write_guarded(ctx, buf, (ULONG)n))
        return (IPTR)IFFERR_READ;
    r = ReadChunkBytes(iff, ctx->mem + buf, n);
    iff_out(ctx, m, iff);
    iff_contexts_refresh(ctx, m);
    return (IPTR)r;
}

/* -66: WriteChunkBytes(A0=iff, A1=buf, D0=numBytes) */
static IPTR thunk_iffparse_WriteChunkBytes_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), buf = THUNK_A(1);
    LONG n = (LONG)THUNK_D(0), r;
    struct IFFHandle *iff = iff_in(ctx, m);

    if (!iff)
        return (IPTR)IFFERR_NOMEM;
    if (n <= 0)
        return 0;
    if (!m68k_in_mem(ctx, buf, (ULONG)n))
        return (IPTR)IFFERR_WRITE;
    r = WriteChunkBytes(iff, ctx->mem + buf, n);
    iff_out(ctx, m, iff);
    iff_contexts_refresh(ctx, m);
    return (IPTR)r;
}

/* -72: ReadChunkRecords(A0=iff, A1=buf, D0=bytesPerRecord, D1=numRecords) */
static IPTR thunk_iffparse_ReadChunkRecords_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), buf = THUNK_A(1);
    LONG bpr = (LONG)THUNK_D(0), nr = (LONG)THUNK_D(1), r;
    struct IFFHandle *iff = iff_in(ctx, m);

    if (!iff)
        return (IPTR)IFFERR_NOMEM;
    if (bpr <= 0 || nr <= 0)
        return 0;
    if ((ULONG)bpr > ctx->mem_size / (ULONG)nr ||
        !m68k_in_mem(ctx, buf, (ULONG)bpr * (ULONG)nr) ||
        m68k_guest_write_guarded(ctx, buf, (ULONG)bpr * (ULONG)nr))
        return (IPTR)IFFERR_READ;
    r = ReadChunkRecords(iff, ctx->mem + buf, bpr, nr);
    iff_out(ctx, m, iff);
    iff_contexts_refresh(ctx, m);
    return (IPTR)r;
}

/* -78: WriteChunkRecords(A0=iff, A1=buf, D0=bytesPerRecord, D1=numRecords) */
static IPTR thunk_iffparse_WriteChunkRecords_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), buf = THUNK_A(1);
    LONG bpr = (LONG)THUNK_D(0), nr = (LONG)THUNK_D(1), r;
    struct IFFHandle *iff = iff_in(ctx, m);

    if (!iff)
        return (IPTR)IFFERR_NOMEM;
    if (bpr <= 0 || nr <= 0)
        return 0;
    if ((ULONG)bpr > ctx->mem_size / (ULONG)nr ||
        !m68k_in_mem(ctx, buf, (ULONG)bpr * (ULONG)nr))
        return (IPTR)IFFERR_WRITE;
    r = WriteChunkRecords(iff, ctx->mem + buf, bpr, nr);
    iff_out(ctx, m, iff);
    iff_contexts_refresh(ctx, m);
    return (IPTR)r;
}

/* -102/-108/-198: 68k hooks cannot be called directly by native iffparse. */
static IPTR thunk_iffparse_EntryHandler_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx; (void)cpu;
    return (IPTR)IFFERR_NOHOOK;
}

static IPTR thunk_iffparse_ExitHandler_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx; (void)cpu;
    return (IPTR)IFFERR_NOHOOK;
}

static IPTR thunk_iffparse_SetLocalItemPurge_m(struct M68KEmuContext *ctx, void *cpu)
{
    (void)ctx; (void)cpu;
    return 0;
}

/* -228: InitIFF(A0=iff, D0=flags, A1=streamHook): never pass a 68k Hook
   pointer to native iffparse; pass NULL so OpenIFF fails with IFFERR_NOHOOK
   instead of jumping to 68k code. */
static IPTR thunk_iffparse_InitIFF_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0);
    UWORD i = iff_shadow_index(ctx, m, "IFFHandle");
    struct IFFHandle *iff;

    if (i == ctx->num_shadows || ctx->shadow_map[i].stream_native[1])
        return 0;
    iff = ctx->shadow_map[i].native_ptr;
    ctx->shadow_map[i].streams_valid = IFF_STREAM_NONE;
    InitIFF(iff, (LONG)THUNK_D(0) & (IFFF_FSEEK | IFFF_RSEEK), NULL);
    iff_out(ctx, m, iff);
    return 0;
}

/* Keep the clipboard's type and lifetime alongside its opaque handle. */
static IPTR thunk_iffparse_OpenClipboard_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *l = shadow_find_layout("ClipboardHandle");
    struct ClipboardHandle *clip;
    ULONG h;

    if (!l || !(clip = OpenClipboard((LONG)THUNK_D(0))))
        return 0;
    h = m68k_bptr_out(ctx, MKBADDR(clip));
    if (!h || !shadow_register(ctx, h, clip, l->shadow_type))
    {
        m68k_bptr_drop(ctx, h);
        CloseClipboard(clip);
        return 0;
    }
    return h;
}

static void iff_clip_close(struct M68KEmuContext *ctx, ULONG h)
{
    UWORD i = iff_shadow_index(ctx, h, "ClipboardHandle");

    if (i < ctx->num_shadows)
    {
        struct ClipboardHandle *clip = ctx->shadow_map[i].native_ptr;

        if (iff_handle_in(ctx, h) == MKBADDR(clip))
            m68k_bptr_drop(ctx, h);
        shadow_remove(ctx, h);
        CloseClipboard(clip);
    }
}

/* -252: CloseClipboard(A0=clipHandle) */
static IPTR thunk_iffparse_CloseClipboard_m(struct M68KEmuContext *ctx, void *cpu)
{
    iff_clip_close(ctx, THUNK_A(0));
    return 0;
}

/* -270: IDtoStr(D0=id, A0=buf) */
static IPTR thunk_iffparse_IDtoStr_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0);

    if (!m68k_in_mem(ctx, m, 5) || m68k_guest_write_guarded(ctx, m, 5))
        return 0;
    IDtoStr((LONG)THUNK_D(0), (STRPTR)(ctx->mem + m));
    return m;
}

/* -30: AllocIFF() */
static IPTR thunk_iffparse_AllocIFF_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *l = shadow_find_layout("IFFHandle");
    struct IFFHandle *iff;
    ULONG m;

    if (!l || !(iff = AllocIFF()))
        return 0;
    if (!(m = shadow_create(ctx, l, iff)))
    {
        FreeIFF(iff);
        return 0;
    }
    m68k_write32(ctx, m, 0);
    iff_out(ctx, m, iff);
    return m;
}

static void iff_locals_drop(struct M68KEmuContext *ctx, ULONG miff);

/* -54: FreeIFF(A0=iff) */
static IPTR thunk_iffparse_FreeIFF_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0);
    UWORD i = iff_shadow_index(ctx, m, "IFFHandle");
    struct IFFHandle *iff;

    if (i == ctx->num_shadows)
        return 0;
    iff = ctx->shadow_map[i].native_ptr;
    iff_recs_drop(ctx, m, iff, TRUE);
    FreeIFF(iff);
    iff_locals_drop(ctx, m);
    shadow_destroy(ctx, shadow_find_layout("IFFHandle"), m);
    return 0;
}

/* PropChunks, StopChunks, CollectionChunks: the (type, id) pairs are
   big-endian longs in the program's memory, the native call reads a native
   copy of them. As natively, a count below 1 registers nothing; an array
   that does not lie in the program's memory is refused. */
static IPTR iff_pairs(struct M68KEmuContext *ctx, void *cpu, int which)
{
    struct IFFHandle *iff;
    ULONG a = THUNK_A(1);
    LONG n = (LONG)THUNK_D(0), r, *pairs;

    if (n <= 0)
        return 0;
    if (!(iff = iff_in(ctx, THUNK_A(0))) || (ULONG)n > ctx->mem_size / 8 ||
        !m68k_in_mem(ctx, a, (ULONG)n * 8) || !(pairs = AllocVec((ULONG)n * 8, MEMF_ANY)))
        return (IPTR)IFFERR_NOMEM;
    for (LONG i = 0; i < n * 2; i++)
        pairs[i] = (LONG)m68k_read32(ctx, a + (ULONG)i * 4);
    r = which == 0 ? PropChunks(iff, pairs, n) :
        which == 1 ? StopChunks(iff, pairs, n) : CollectionChunks(iff, pairs, n);
    FreeVec(pairs);
    return (IPTR)r;
}

/* -120: PropChunks(A0=iff, A1=propArray, D0=numPairs) */
static IPTR thunk_iffparse_PropChunks_m(struct M68KEmuContext *ctx, void *cpu)
{
    return iff_pairs(ctx, cpu, 0);
}

/* -132: StopChunks(A0=iff, A1=propArray, D0=numPairs) */
static IPTR thunk_iffparse_StopChunks_m(struct M68KEmuContext *ctx, void *cpu)
{
    return iff_pairs(ctx, cpu, 1);
}

/* -144: CollectionChunks(A0=iff, A1=propArray, D0=numPairs) */
static IPTR thunk_iffparse_CollectionChunks_m(struct M68KEmuContext *ctx, void *cpu)
{
    return iff_pairs(ctx, cpu, 2);
}

/* a 68k ContextNode with the four longs as they are now; the program
   does not walk the parser's stack through it, so it has no links */
static ULONG iff_cn_out(struct M68KEmuContext *ctx, ULONG miff, struct ContextNode *cn)
{
    const struct M68KStructLayout *l = shadow_find_layout("ContextNode");
    ULONG m;

    if (!cn || !l || !(m = iff_rec(ctx, miff, cn, l->shadow_type, l->m68k_size, 0, 0)))
        return 0;
    iff_cn_write(ctx, m, cn);
    return m;
}

/* -174: CurrentChunk(A0=iff) */
static IPTR thunk_iffparse_CurrentChunk_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG miff = THUNK_A(0);
    struct IFFHandle *iff = iff_in(ctx, miff);

    return iff ? iff_cn_out(ctx, miff, CurrentChunk(iff)) : 0;
}

/* -168: FindPropContext(A0=iff) */
static IPTR thunk_iffparse_FindPropContext_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG miff = THUNK_A(0);
    struct IFFHandle *iff = iff_in(ctx, miff);

    return iff ? iff_cn_out(ctx, miff, FindPropContext(iff)) : 0;
}

/* -180: ParentChunk(A0=contextNode): a node one of the calls above gave */
static IPTR thunk_iffparse_ParentChunk_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *l = shadow_find_layout("ContextNode");
    ULONG mcn = THUNK_A(0);

    for (UWORD i = 0; l && mcn && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mcn && ctx->shadow_map[i].type == l->shadow_type)
        {
            ULONG miff = IFFREC_OWNER(i);

            return iff_cn_out(ctx, miff, ParentChunk(ctx->shadow_map[i].native_ptr));
        }
    return 0;
}

/* -156: FindProp(A0=iff, D0=type, D1=id): sp_Data points at a copy of the
   property right after the StoredProperty */
static IPTR thunk_iffparse_FindProp_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *l = shadow_find_layout("StoredProperty");
    ULONG miff = THUNK_A(0), type = THUNK_D(0), id = THUNK_D(1), size, m;
    struct IFFHandle *iff = iff_in(ctx, miff);
    struct StoredProperty *sp;

    if (!l || !iff || !(sp = FindProp(iff, type, id)))
        return 0;
    size = sp->sp_Size > 0 && sp->sp_Data ? (ULONG)sp->sp_Size : 0;
    if (ctx->mem_size < 8 || size > ctx->mem_size - 8 ||
        !(m = iff_rec(ctx, miff, sp, l->shadow_type, 8 + size, type, id)))
        return 0;
    m68k_write32(ctx, m, size);
    m68k_write32(ctx, m + 4, m + 8);
    if (size)
        memcpy(ctx->mem + m + 8, sp->sp_Data, size);
    return m;
}

static ULONG iff_ci_bytes(const struct CollectionItem *ci)
{
    return ci->ci_Size > 0 && ci->ci_Data ? (ULONG)ci->ci_Size : 0;
}

/* -162: FindCollection(A0=iff, D0=type, D1=id): the chain in one block,
   each item followed by its data, padded to longs */
static IPTR thunk_iffparse_FindCollection_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *l = shadow_find_layout("CollectionItem");
    ULONG miff = THUNK_A(0), type = THUNK_D(0), id = THUNK_D(1), size = 0, m, pos;
    struct IFFHandle *iff = iff_in(ctx, miff);
    struct CollectionItem *head, *ci;

    if (!l || !iff || !(head = FindCollection(iff, type, id)))
        return 0;
    for (ci = head; ci; ci = ci->ci_Next)
    {
        ULONG n = iff_ci_bytes(ci), step;

        /* the block must fit the program's memory, which also ends the walk */
        if (ctx->mem_size < 15 || n > ctx->mem_size - 15)
            return 0;
        step = 12 + ((n + 3) & ~3UL);
        if (ctx->mem_size - size < step)
            return 0;
        size += step;
    }
    if (!(m = iff_rec(ctx, miff, head, l->shadow_type, size, type, id)))
        return 0;
    for (ci = head, pos = m; ci; ci = ci->ci_Next)
    {
        ULONG n = iff_ci_bytes(ci), next = pos + 12 + ((n + 3) & ~3UL);

        m68k_write32(ctx, pos, ci->ci_Next ? next : 0);
        m68k_write32(ctx, pos + 4, n);
        m68k_write32(ctx, pos + 8, pos + 12);
        if (n)
            memcpy(ctx->mem + pos + 12, ci->ci_Data, n);
        pos = next;
    }
    return m;
}

/* Local items use guest memory for the public fields and user data. The
   native data area holds only the bridge context needed by the purge hook. */
static UWORD iff_local_index(struct M68KEmuContext *ctx, const struct LocalContextItem *item)
{
    const struct M68KStructLayout *l = shadow_find_layout("LocalContextItem");

    for (UWORD i = 0; l && item && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == l->shadow_type && ctx->shadow_map[i].native_ptr == item)
            return i;
    return ctx->num_shadows;
}

AROS_UFH3(static IPTR, iff_local_purge,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(struct LocalContextItem *, item, A2),
    AROS_UFHA(APTR, command, A1))
{
    AROS_USERFUNC_INIT
    struct M68KEmuContext *ctx = *(struct M68KEmuContext **)LocalItemData(item);
    UWORD i = iff_local_index(ctx, item);

    (void)hook;
    (void)command;
    if (i < ctx->num_shadows)
        iff_rec_free(ctx, i);
    FreeLocalItem(item);
    return 0;
    AROS_USERFUNC_EXIT
}

static struct Hook iff_local_purge_hook = { .h_Entry = (HOOKFUNC)iff_local_purge };

static IPTR thunk_iffparse_AllocLocalItem_m(struct M68KEmuContext *ctx, void *cpu)
{
    const struct M68KStructLayout *l = shadow_find_layout("LocalContextItem");
    ULONG type = THUNK_D(0), id = THUNK_D(1), ident = THUNK_D(2), bytes = THUNK_D(3);
    struct LocalContextItem *item;
    ULONG m;

    if (!l || l->m68k_size > ctx->mem_size || bytes > ctx->mem_size - l->m68k_size)
        return 0;
    item = AllocLocalItem((LONG)type, (LONG)id, (LONG)ident, sizeof(ctx));
    if (!item)
        return 0;
    m = iff_rec(ctx, 0, item, l->shadow_type, l->m68k_size + bytes, 0, 0);
    if (!m)
    {
        FreeLocalItem(item);
        return 0;
    }
    *(struct M68KEmuContext **)LocalItemData(item) = ctx;
    SetLocalItemPurge(item, &iff_local_purge_hook);
    m68k_write32(ctx, m + 8, id);
    m68k_write32(ctx, m + 12, type);
    m68k_write32(ctx, m + 16, ident);
    return m;
}

static IPTR thunk_iffparse_LocalItemData_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0);
    UWORD i = iff_shadow_index(ctx, m, "LocalContextItem");
    const struct M68KStructLayout *l = shadow_find_layout("LocalContextItem");

    return i < ctx->num_shadows && l && (IPTR)IFFREC_SIZE(i) > l->m68k_size ? m + l->m68k_size : 0;
}

static IPTR thunk_iffparse_FreeLocalItem_m(struct M68KEmuContext *ctx, void *cpu)
{
    UWORD i = iff_shadow_index(ctx, THUNK_A(0), "LocalContextItem");

    if (i < ctx->num_shadows && !IFFREC_OWNER(i))
    {
        FreeLocalItem(ctx->shadow_map[i].native_ptr);
        iff_rec_free(ctx, i);
    }
    return 0;
}

static IPTR thunk_iffparse_FindLocalItem_m(struct M68KEmuContext *ctx, void *cpu)
{
    struct IFFHandle *iff = iff_in(ctx, THUNK_A(0));
    UWORD i;

    if (!iff)
        return 0;
    i = iff_local_index(ctx, FindLocalItem(iff, (LONG)THUNK_D(0), (LONG)THUNK_D(1), (LONG)THUNK_D(2)));
    return i < ctx->num_shadows ? ctx->shadow_map[i].m68k_addr : 0;
}

static struct LocalContextItem *iff_local_for_store(struct M68KEmuContext *ctx, ULONG m)
{
    UWORD i = iff_shadow_index(ctx, m, "LocalContextItem");
    struct LocalContextItem *item;
    ULONG ident;

    if (i == ctx->num_shadows || IFFREC_OWNER(i))
        return NULL;
    item = ctx->shadow_map[i].native_ptr;
    /* The parser interprets these identifiers as records with private data. */
    ident = (ULONG)item->lci_Ident;
    if (ident == IFFLCI_PROP || ident == IFFLCI_COLLECTION ||
        ident == IFFLCI_ENTRYHANDLER || ident == IFFLCI_EXITHANDLER)
        return NULL;
    return item;
}

static IPTR thunk_iffparse_StoreLocalItem_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG miff = THUNK_A(0);
    struct IFFHandle *iff = iff_in(ctx, miff);
    struct LocalContextItem *item = iff_local_for_store(ctx, THUNK_A(1));
    LONG pos = (LONG)THUNK_D(0), r;

    if (!iff || !item)
        return (IPTR)IFFERR_NOMEM;
    if (pos != IFFSLI_ROOT && pos != IFFSLI_TOP && pos != IFFSLI_PROP)
        return (IPTR)IFFERR_NOSCOPE;
    r = StoreLocalItem(iff, item, pos);
    if (!r)
        IFFREC_OWNER(iff_local_index(ctx, item)) = miff;
    return (IPTR)r;
}

static IPTR thunk_iffparse_StoreItemInContext_m(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG miff = THUNK_A(0);
    struct IFFHandle *iff = iff_in(ctx, miff);
    struct LocalContextItem *item = iff_local_for_store(ctx, THUNK_A(1));
    UWORD i = iff_shadow_index(ctx, THUNK_A(2), "ContextNode");

    if (iff && item && i < ctx->num_shadows && IFFREC_OWNER(i) == miff)
    {
        StoreItemInContext(iff, item, ctx->shadow_map[i].native_ptr);
        IFFREC_OWNER(iff_local_index(ctx, item)) = miff;
    }
    return 0;
}

/* FreeIFF purges the root. When CloseIFF could not run, items in surviving
   native contexts must also be detached before their bridge records go. */
static void iff_locals_drop(struct M68KEmuContext *ctx, ULONG miff)
{
    const struct M68KStructLayout *l = shadow_find_layout("LocalContextItem");
    UWORD i = 0;

    while (l && i < ctx->num_shadows)
        if (ctx->shadow_map[i].type == l->shadow_type && IFFREC_OWNER(i) == miff)
        {
            struct LocalContextItem *item = ctx->shadow_map[i].native_ptr;

            if (miff)
                Remove((struct Node *)item);
            FreeLocalItem(item);
            iff_rec_free(ctx, i);
        }
        else
            i++;
}

void m68k_iffparse_cleanup(struct M68KEmuContext *ctx)
{
    const struct M68KStructLayout *l = shadow_find_layout("IFFHandle");
    const struct M68KStructLayout *clip_layout = shadow_find_layout("ClipboardHandle");
    UWORD i = 0;

    while (l && i < ctx->num_shadows)
    {
        if (ctx->shadow_map[i].type == l->shadow_type)
        {
            ULONG m = ctx->shadow_map[i].m68k_addr;
            struct IFFHandle *iff = ctx->shadow_map[i].native_ptr;
            BOOL live = iff_open_stream_live(ctx, i);

            iff_recs_drop(ctx, m, iff, TRUE);
            i = iff_shadow_index(ctx, m, "IFFHandle");   /* the drop can move entries */
            if (live)
                CloseIFF(iff);
            else if (i < ctx->num_shadows && ctx->shadow_map[i].stream_native[1])
                iff_close_dead(ctx, i);
            FreeIFF(iff);
            iff_locals_drop(ctx, m);
            shadow_destroy(ctx, l, m);
            i = 0;
        }
        else
            i++;
    }
    iff_locals_drop(ctx, 0);
    for (i = 0; clip_layout && i < ctx->num_shadows; )
        if (ctx->shadow_map[i].type == clip_layout->shadow_type)
            iff_clip_close(ctx, ctx->shadow_map[i].m68k_addr);
        else
            i++;
}

const struct M68KThunkEntry m68kemu_thunks_iffparse_manual[] = {
    { 30, thunk_iffparse_AllocIFF_m },
    { 36, thunk_iffparse_OpenIFF_m },
    { 42, thunk_iffparse_ParseIFF_m },
    { 48, thunk_iffparse_CloseIFF_m },
    { 54, thunk_iffparse_FreeIFF_m },
    { 60, thunk_iffparse_ReadChunkBytes_m },
    { 66, thunk_iffparse_WriteChunkBytes_m },
    { 72, thunk_iffparse_ReadChunkRecords_m },
    { 78, thunk_iffparse_WriteChunkRecords_m },
    { 84, thunk_iffparse_PushChunk_m },
    { 90, thunk_iffparse_PopChunk_m },
    { 102, thunk_iffparse_EntryHandler_m },
    { 108, thunk_iffparse_ExitHandler_m },
    { 114, thunk_iffparse_PropChunk_m },
    { 120, thunk_iffparse_PropChunks_m },
    { 126, thunk_iffparse_StopChunk_m },
    { 132, thunk_iffparse_StopChunks_m },
    { 138, thunk_iffparse_CollectionChunk_m },
    { 144, thunk_iffparse_CollectionChunks_m },
    { 150, thunk_iffparse_StopOnExit_m },
    { 156, thunk_iffparse_FindProp_m },
    { 162, thunk_iffparse_FindCollection_m },
    { 168, thunk_iffparse_FindPropContext_m },
    { 174, thunk_iffparse_CurrentChunk_m },
    { 180, thunk_iffparse_ParentChunk_m },
    { 186, thunk_iffparse_AllocLocalItem_m },
    { 192, thunk_iffparse_LocalItemData_m },
    { 198, thunk_iffparse_SetLocalItemPurge_m },
    { 204, thunk_iffparse_FreeLocalItem_m },
    { 210, thunk_iffparse_FindLocalItem_m },
    { 216, thunk_iffparse_StoreLocalItem_m },
    { 222, thunk_iffparse_StoreItemInContext_m },
    { 228, thunk_iffparse_InitIFF_m },
    { 234, thunk_iffparse_InitIFFasDOS_m },
    { 240, thunk_iffparse_InitIFFasClip_m },
    { 246, thunk_iffparse_OpenClipboard_m },
    { 252, thunk_iffparse_CloseClipboard_m },
    { 270, thunk_iffparse_IDtoStr_m },
};
const ULONG m68kemu_thunks_iffparse_manual_count =
    sizeof(m68kemu_thunks_iffparse_manual) / sizeof(m68kemu_thunks_iffparse_manual[0]);
