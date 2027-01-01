/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
/* m68kemu_shadow.c — Generic struct shadow engine + generated layout tables */

#include <aros/debug.h>
#include <exec/types.h>
#include <exec/ports.h>
#include <exec/execbase.h>
#include <devices/conunit.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <string.h>
#include <stddef.h>

#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <graphics/displayinfo.h>
#include <graphics/gfxbase.h>
#include <libraries/asl.h>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"

/* Shadow table ops (defined in m68kemu_thunks.c) */
extern ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);
extern void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);
extern void  shadow_remove(struct M68KEmuContext *ctx, ULONG m68k_addr);

/* ── Generated layout tables (297 structs, 3163 fields) ── */
/*
 * An SMP exec keeps the running task, the quantum and the nest counts per
 * CPU. ExecBase has placeholders of the same size and position there.
 */
#if defined(__AROSEXEC_SMP__)
#define ThisTask    SMPPrivate1
#define Quantum     SMPPrivate2
#define Elapsed     SMPPrivate3
#define IDNestCnt   SMPPrivate4
#define TDNestCnt   SMPPrivate5
#endif
#include "m68kemu_shadow_layouts.h"
#if defined(__AROSEXEC_SMP__)
#undef ThisTask
#undef Quantum
#undef Elapsed
#undef IDNestCnt
#undef TDNestCnt
#endif

/* ── Engine ── */

static void sync_fields(struct M68KEmuContext *ctx,
                        const struct M68KFieldMap *fields,
                        ULONG m68k_base, void *native)
{
    for (const struct M68KFieldMap *f = fields; f->type != SF_END; f++)
    {
        UBYTE *src = (UBYTE *)native + f->native_off;
        switch (f->type) {
        case SF_BYTE:
            ctx->mem[m68k_base + f->m68k_off] = *src;
            break;
        case SF_WORD:
            m68k_write16(ctx, m68k_base + f->m68k_off, *(UWORD *)src);
            break;
        case SF_LONG:
            m68k_write32(ctx, m68k_base + f->m68k_off, *(ULONG *)src);
            break;
        case SF_PTR: {
            void *ptr = *(void **)src;
            if (!ptr) { m68k_write32(ctx, m68k_base + f->m68k_off, 0); break; }
            /* Check if this native pointer already has a shadow */
            ULONG existing = 0;
            for (UWORD i = 0; i < ctx->num_shadows; i++)
                if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == ptr &&
                    ctx->shadow_map[i].type == f->shadow_type)
                    { existing = ctx->shadow_map[i].m68k_addr; break; }
            if (existing) {
                m68k_write32(ctx, m68k_base + f->m68k_off, existing);
            } else if (f->sub_layout) {
                /* Known struct type — create a proper sub-shadow */
                ULONG mp = M68KEmu_HeapAlloc(ctx, f->sub_layout->m68k_size, 0);
                if (mp) {
                    shadow_register(ctx, mp, ptr, f->shadow_type);
                    m68k_write32(ctx, m68k_base + f->m68k_off, mp);
                    sync_fields(ctx, f->sub_layout->fields, mp, ptr);
                } else {
                    m68k_write32(ctx, m68k_base + f->m68k_off, 0);
                }
            } else {
                /* Unknown struct — write 0 rather than an empty placeholder
                   that m68k code would dereference into garbage */
                m68k_write32(ctx, m68k_base + f->m68k_off, 0);
            }
            break;
        }
        }
    }
}

/* DOS describes the allocation. Exec describes the active stack, which
   StackSwap can replace. A native-only task has no guest stack addresses,
   so its native pr_StackSize stays as copied by layout. */
void m68k_task_stack(struct M68KEmuContext *ctx, ULONG mtask, struct Task *task)
{
    ULONG lower = 0, upper = 0, sp = 0;
    struct M68KTaskState *ts;

    if (!mtask)
        return;
    if (task == ctx->emu_task ||
        (!ctx->emu_task && !ctx->main_task_reused && task == FindTask(NULL)))
    {
        lower = ctx->stack_bottom;
        upper = ctx->stack_top;
        if (upper)
            sp = upper - 4;
    }
    else
    {
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == task &&
                ctx->shadow_map[i].child_stack_upper)
            {
                lower = ctx->shadow_map[i].child_stack_lower;
                upper = ctx->shadow_map[i].child_stack_upper;
                sp = upper - M68KEMU_CHILD_STACK_RESERVE - 4;
                break;
            }
    }
    if (task->tc_Node.ln_Type == NT_PROCESS)
    {
        if (upper)
            m68k_write32(ctx, mtask + M68K_PR_STACKSIZE, upper - lower);
        m68k_write32(ctx, mtask + M68K_PR_STACKBASE, upper >> 2);
    }
    ts = m68k_ts_find(ctx, task);
    if (ts)
    {
        if (ts->stk_upper)
        {
            lower = ts->stk_lower;
            upper = ts->stk_upper;
        }
        if (upper)
        {
            if (ctx->eng_active && ctx->eng_caller == task)
                sp = 0;
            else
            {
                void *cpu = ts->cur_cpu ? ts->cur_cpu : ts->run_cpu;
                if (cpu)
                    sp = M68KEmu_GetA(cpu, 7);
            }
        }
    }
    m68k_write32(ctx, mtask + M68K_TC_SPREG, sp);
    m68k_write32(ctx, mtask + M68K_TC_SPLOWER, lower);
    m68k_write32(ctx, mtask + M68K_TC_SPUPPER, upper);
}

void m68k_set_child_stack(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task,
                          ULONG lower, ULONG upper)
{
    for (UWORD i = 0; mproc && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mproc && ctx->shadow_map[i].native_ptr == task)
        {
            ctx->shadow_map[i].child_stack_lower = lower;
            ctx->shadow_map[i].child_stack_upper = upper;
            if (!upper && task->tc_Node.ln_Type == NT_PROCESS)
                m68k_write32(ctx, mproc + M68K_PR_STACKSIZE, 0);
            m68k_task_stack(ctx, mproc, task);
            return;
        }
}

/* Process streams use the same handles as Input() and Output(). Each
   field is written when the guest Process is first seen, and again only
   when what was written no longer stands for the native stream: the
   stream is another one, or it has another handle now. Otherwise the
   field is left alone, so a value the program stores in its own pr_CIS,
   pr_COS or pr_CES stays. What was last written is kept with the
   Process's entry in the registry; equal handles alone would not show
   that the stream is the same, since a dropped handle is given out again. */
void m68k_process_streams(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    static const UWORD field[3] = { M68K_PR_CIS, M68K_PR_COS, M68K_PR_CES };
    struct Process *proc;
    BPTR native[3];
    UWORD e;

    if (!mproc || !task || task->tc_Node.ln_Type != NT_PROCESS)
        return;
    for (e = 0; e < ctx->num_shadows && ctx->shadow_map[e].m68k_addr != mproc; e++)
        ;
    if (e == ctx->num_shadows || ctx->shadow_map[e].exec_task)
        return;
    proc = (struct Process *)task;
    native[0] = proc->pr_CIS;
    native[1] = proc->pr_COS;
    native[2] = proc->pr_CES;
    for (int i = 0; i < 3; i++)
    {
        ULONG handle = m68k_fh_stream(ctx, native[i]);

        if (ctx->shadow_map[e].streams_valid &&
            ctx->shadow_map[e].stream_native[i] == native[i] &&
            ctx->shadow_map[e].stream_handle[i] == handle)
            continue;
        m68k_write32(ctx, mproc + field[i], handle);
        ctx->shadow_map[e].stream_native[i] = native[i];
        ctx->shadow_map[e].stream_handle[i] = handle;
    }
    ctx->shadow_map[e].streams_valid = TRUE;
}

/* A Process's own port, pr_MsgPort, in the guest Process. Its bytes are
   written from the native port when a lookup makes a guest Process, when
   the main Process is set up with the 68k ExecBase, and again when the
   main task takes over before execution: ln_Type NT_MSGPORT, the native
   mp_Flags and mp_SigBit (a program waits on 1 << mp_SigBit itself), mp_SigTask
   pointing at this guest Process, and a valid empty list that stays
   empty, because native messages are not shown here. GetMsg and WaitPort
   reach the native port once it is registered, when a lookup creates a
   Process shadow or when the main task takes over. The main program can
   use the port from SysBase->ThisTask as soon as it starts. */
void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    struct MsgPort *port = &((struct Process *)task)->pr_MsgPort;
    ULONG mport = mproc + M68K_PR_MSGPORT, l = mport + 20;

    memset(ctx->mem + mport, 0, M68K_SIZEOF_MSGPORT);
    ctx->mem[mport + 8]  = NT_MSGPORT;          /* ln_Type */
    ctx->mem[mport + 14] = port->mp_Flags;
    ctx->mem[mport + 15] = port->mp_SigBit;
    m68k_write32(ctx, mport + 16, mproc);       /* mp_SigTask */
    m68k_write32(ctx, l + 0, l + 4);            /* mp_MsgList: lh_Head */
    m68k_write32(ctx, l + 4, 0);                /* lh_Tail */
    m68k_write32(ctx, l + 8, l);                /* lh_TailPred */
    ctx->mem[l + 12] = NT_MESSAGE;              /* lh_Type */
}

/* SelectInput() (which 0) or SelectOutput() (which 1) chose a stream for
   this Process: its guest Process shows the choice at once, also over a
   value the program had stored in the field itself. */
void m68k_process_stream_selected(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task,
                                  int which, BPTR stream)
{
    static const UWORD field[2] = { M68K_PR_CIS, M68K_PR_COS };

    if (!mproc || !task || task->tc_Node.ln_Type != NT_PROCESS || which < 0 || which > 1)
        return;
    for (UWORD e = 0; e < ctx->num_shadows; e++)
        if (ctx->shadow_map[e].m68k_addr == mproc)
        {
            if (ctx->shadow_map[e].exec_task)
                return;
            ULONG handle = m68k_fh_stream(ctx, stream);
            m68k_write32(ctx, mproc + field[which], handle);
            ctx->shadow_map[e].stream_native[which] = stream;
            ctx->shadow_map[e].stream_handle[which] = handle;
            return;
        }
}

/* Process pr_CurrentDir is a native BPTR lock, not a containment pointer.
   Project it only for the program's own processes (ctx->emu_task and tasks
   with a task state), leaving foreign native processes at 0 so looking up
   another native process does not allocate an unretired borrowed handle.
   Return early when the native pr_CurrentDir equals the one already
   projected, before looking up a handle (FindTask(NULL) runs in tight loops)
   and preserving direct guest writes while the native lock is unchanged. */
void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    struct Process *proc;
    BPTR native;
    ULONG handle;
    UWORD e;

    if (!mproc || !task || task->tc_Node.ln_Type != NT_PROCESS)
        return;
    if (task != ctx->emu_task && !m68k_ts_find(ctx, task))
        return;
    for (e = 0; e < ctx->num_shadows && ctx->shadow_map[e].m68k_addr != mproc; e++)
        ;
    if (e == ctx->num_shadows || ctx->shadow_map[e].exec_task)
        return;
    proc = (struct Process *)task;
    native = proc->pr_CurrentDir;
    if (ctx->shadow_map[e].curdir_valid &&
        ctx->shadow_map[e].curdir_native == native)
        return;
    handle = m68k_lock_current_unchanged(ctx, native);
    m68k_write32(ctx, mproc + M68K_PR_CURRENTDIR, handle);
    ctx->shadow_map[e].curdir_valid = TRUE;
    ctx->shadow_map[e].curdir_native = native;
}

/* CurrentDir() chose a directory for this Process: if the process already
   has a shadow (including the main process's ctx->m68k_proc before its
   first FindTask()), update its guest pr_CurrentDir at once, also over a
   value the program wrote to the field itself. */
void m68k_process_curdir_selected(struct M68KEmuContext *ctx, struct Task *task, BPTR lock)
{
    const struct M68KStructLayout *tl;
    ULONG handle;
    UWORD e;

    if (!task || task->tc_Node.ln_Type != NT_PROCESS)
        return;
    if (task == ctx->emu_task && ctx->m68k_proc)
    {
        for (e = 0; e < ctx->num_shadows && ctx->shadow_map[e].m68k_addr != ctx->m68k_proc; e++)
            ;
        if (e < ctx->num_shadows)
        {
            handle = m68k_lock_current_unchanged(ctx, lock);
            m68k_write32(ctx, ctx->m68k_proc + M68K_PR_CURRENTDIR, handle);
            ctx->shadow_map[e].curdir_valid = TRUE;
            ctx->shadow_map[e].curdir_native = lock;
        }
        return;
    }
    tl = shadow_find_layout("Task");
    if (!tl)
        return;
    for (e = 0; e < ctx->num_shadows; e++)
        if (!ctx->shadow_map[e].saved_addr_only && ctx->shadow_map[e].native_ptr == task &&
            ctx->shadow_map[e].type == tl->shadow_type)
        {
            if (ctx->shadow_map[e].exec_task)
                return;
            handle = m68k_lock_current_unchanged(ctx, lock);
            m68k_write32(ctx, ctx->shadow_map[e].m68k_addr + M68K_PR_CURRENTDIR, handle);
            ctx->shadow_map[e].curdir_valid = TRUE;
            ctx->shadow_map[e].curdir_native = lock;
            return;
        }
}

/* A Screen's embedded ViewPort and RastPort are passed on by address, and
   its ColorMap goes to the pen functions: give them shadows as well. */
/* A deep screen's ColorMap has 256 entries, but only the 8 the palette prefs
   set have colours; the free ones are black. Give the free pens an AGA-like
   palette (the pointer colours in 17-19 as on AGA, a 6x6x6 colour cube, then
   a grey ramp), once per ColorMap, so a
   program that draws or shows pens by number sees 256 colours. Allocated
   pens are left alone and ObtainPen() still sets a free pen's colour. */
static void m68k_aga_palette(struct M68KEmuContext *ctx, struct Screen *scr)
{
    struct ColorMap *cm = scr->ViewPort.ColorMap;
    struct PaletteExtra *pe = cm ? cm->PalExtra : NULL;
    int i, slot = -1;
    WORD idx;

    if (!pe || cm->Count < 256 || !scr->RastPort.BitMap ||
        GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) <= 8)
        return;
    for (i = 0; i < 4; i++)
    {
        if (ctx->aga_cmaps[i] == cm)
            return;
        if (!ctx->aga_cmaps[i] && slot < 0)
            slot = i;
    }
    if (slot < 0)
        return;
    ctx->aga_cmaps[slot] = cm;

    ObtainSemaphore(&pe->pe_Semaphore);
    for (idx = (WORD)pe->pe_FirstFree, i = 0; idx >= 0 && idx < 256 && i < 256;
         idx = ((WORD *)pe->pe_AllocList)[idx], i++)
    {
        ULONG r, g, b;

        if (idx >= 17 && idx <= 19)
        {
            /* the pointer's pens on AGA, which programs use as plain colours */
            static const UBYTE pointer[3][3] = { { 0xee, 0x44, 0x44 }, { 0x00, 0x00, 0x00 }, { 0xee, 0xee, 0xcc } };
            r = pointer[idx - 17][0];
            g = pointer[idx - 17][1];
            b = pointer[idx - 17][2];
        }
        else if (idx < 216)
        {
            r = (idx / 36) * 51;
            g = ((idx / 6) % 6) * 51;
            b = (idx % 6) * 51;
        }
        else
            r = g = b = (idx - 216) * 255 / 39;
        SetRGB32(&scr->ViewPort, idx, r * 0x01010101, g * 0x01010101, b * 0x01010101);
    }
    ReleaseSemaphore(&pe->pe_Semaphore);
}

/* &Screen->LayerInfo (68k offset 224): programs lock the screen's layers
   through it (MUI: LockLayerInfo(&w->WScreen->LayerInfo)). Without an entry
   of its own the address resolves to the 68k copy in the program's memory,
   which is no Layer_Info for native layers.library: its semaphore is not
   one. The entry names the native Layer_Info; shadow_destroy() takes it
   away with the screen's shadow. */
static void screen_layerinfo_register(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr)
{
    const struct M68KStructLayout *lil = shadow_find_layout("Layer_Info");

    if (lil && !shadow_lookup(ctx, ms + M68K_SCR_LAYERINFO))
        shadow_register(ctx, ms + M68K_SCR_LAYERINFO, &scr->LayerInfo, lil->shadow_type);
}

void m68k_input_refresh_mouse(struct M68KEmuContext *ctx)
{
    ULONG ib = M68KEmu_FindLibBase(ctx, "intuition.library");
    const struct IntuitionBase *ibase = ib ? shadow_lookup(ctx, ib) : NULL;

    if (!ibase)
        return;

    /* The input task already serializes Intuition's focus and close actions.
       The GIL protects the guest shadow map. Only copy mouse fields and
       resolve existing shadows here, without taking Intuition locks. */
    const struct Window *win = ibase->ActiveWindow;
    const struct Screen *scr = ibase->ActiveScreen;
    const struct M68KStructLayout *wl = win ? shadow_find_layout("Window") : NULL;
    const struct M68KStructLayout *sl = scr ? shadow_find_layout("Screen") : NULL;
    ULONG active = 0;

    m68k_write16(ctx, ib + M68K_IB_MOUSEY, (UWORD)ibase->MouseY);
    m68k_write16(ctx, ib + M68K_IB_MOUSEX, (UWORD)ibase->MouseX);
    for (UWORD i = 0; i < ctx->num_shadows; i++)
    {
        const void *native = ctx->shadow_map[i].native_ptr;
        ULONG guest = ctx->shadow_map[i].m68k_addr;
        UWORD type = ctx->shadow_map[i].type;

        if (win && native == win && (type == M68K_SHADOW_WINDOW || (wl && type == wl->shadow_type)))
        {
            if (!active || type == M68K_SHADOW_WINDOW)
                active = guest;
            m68k_write16(ctx, guest + M68K_WIN_MOUSEY, (UWORD)win->MouseY);
            m68k_write16(ctx, guest + M68K_WIN_MOUSEX, (UWORD)win->MouseX);
        }
        if (scr && native == scr && (type == M68K_SHADOW_SCREEN || (sl && type == sl->shadow_type)))
        {
            m68k_write16(ctx, guest + M68K_SCR_MOUSEY, (UWORD)scr->MouseY);
            m68k_write16(ctx, guest + M68K_SCR_MOUSEX, (UWORD)scr->MouseX);
        }
    }
    m68k_write32(ctx, ib + M68K_IB_ACTIVEWINDOW, active);
}

void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr)
{
    const struct M68KStructLayout *cml = shadow_find_layout("ColorMap");
    ULONG cm = 0;

    /* the generated table leaves out the fields before the ViewPort that
       programs size their windows from */
    m68k_write16(ctx, ms + 8,  (UWORD)scr->LeftEdge);
    m68k_write16(ctx, ms + 10, (UWORD)scr->TopEdge);
    m68k_write16(ctx, ms + 12, (UWORD)scr->Width);
    m68k_write16(ctx, ms + 14, (UWORD)scr->Height);
    m68k_write16(ctx, ms + M68K_SCR_MOUSEY, (UWORD)scr->MouseY);
    m68k_write16(ctx, ms + M68K_SCR_MOUSEX, (UWORD)scr->MouseX);
    m68k_write16(ctx, ms + 20, scr->Flags);
    ctx->mem[ms + 30] = scr->BarHeight;
    ctx->mem[ms + 31] = scr->BarVBorder;
    ctx->mem[ms + 32] = scr->BarHBorder;
    ctx->mem[ms + 33] = scr->MenuVBorder;
    ctx->mem[ms + 34] = scr->MenuHBorder;
    /* the decoration's real borders: programs placing gadgets from them
       must agree with the window they get */
    ctx->mem[ms + 35] = scr->WBorTop;
    ctx->mem[ms + 36] = scr->WBorLeft;
    ctx->mem[ms + 37] = scr->WBorRight;
    ctx->mem[ms + 38] = scr->WBorBottom;
    if (scr->Font)
    {
        /* struct TextAttr with a copy of the font name, one per font */
        const char *name = (const char *)scr->Font->ta_Name;
        ULONG len = name ? strlen(name) + 1 : 1;
        ULONG ta = 0;
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].native_ptr == scr->Font && ctx->shadow_map[i].type == 42)
                { ta = ctx->shadow_map[i].m68k_addr; break; }
        if (ta)
            m68k_write32(ctx, ms + 40, ta);
        else if ((ta = M68KEmu_HeapAlloc(ctx, 8 + len, 0)))
        {
            shadow_register(ctx, ta, scr->Font, 42);
            memset(ctx->mem + ta, 0, 8 + len);
            if (name)
                memcpy(ctx->mem + ta + 8, name, len);
            m68k_write32(ctx, ta, ta + 8);
            m68k_write16(ctx, ta + 4, scr->Font->ta_YSize);
            ctx->mem[ta + 6] = scr->Font->ta_Style;
            ctx->mem[ta + 7] = scr->Font->ta_Flags;
            m68k_write32(ctx, ms + 40, ta);
        }
    }

    if (!shadow_lookup(ctx, ms + M68K_SCR_VIEWPORT))
        shadow_register(ctx, ms + M68K_SCR_VIEWPORT, &scr->ViewPort, 6);
    if (!shadow_lookup(ctx, ms + M68K_SCR_RASTPORT))
        shadow_register(ctx, ms + M68K_SCR_RASTPORT, &scr->RastPort, 3);
    screen_layerinfo_register(ctx, ms, scr);

    /* sc_BitMap of a screen the program did not open: an AGA-like 8 plane
       description (no planes), so 1 << Depth names the 256 pens of the
       screen's ColorMap rather than 1 << 24 or 1 << 32 */
    if (!m68k_read32(ctx, ms + M68K_SCR_BITMAP + 8))
    {
        ULONG depth = scr->RastPort.BitMap ? GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) : 8;

        m68k_write16(ctx, ms + M68K_SCR_BITMAP + 0, (UWORD)(((scr->Width + 15) >> 4) << 1));
        m68k_write16(ctx, ms + M68K_SCR_BITMAP + 2, (UWORD)scr->Height);
        ctx->mem[ms + M68K_SCR_BITMAP + 4] = 0;
        ctx->mem[ms + M68K_SCR_BITMAP + 5] = (UBYTE)(depth > 8 ? 8 : depth);
        m68k_write32(ctx, ms + M68K_SCR_RASTPORT + 4, ms + M68K_SCR_BITMAP);
    }
    m68k_aga_palette(ctx, scr);
    if (!scr->ViewPort.ColorMap || !cml)
        return;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only &&
            ctx->shadow_map[i].native_ptr == scr->ViewPort.ColorMap)
            { cm = ctx->shadow_map[i].m68k_addr; break; }
    if (!cm && (cm = M68KEmu_HeapAlloc(ctx, cml->m68k_size, 0)))
    {
        if (shadow_register(ctx, cm, scr->ViewPort.ColorMap, cml->shadow_type))
            sync_fields(ctx, cml->fields, cm, scr->ViewPort.ColorMap);
        else
        {
            M68KEmu_HeapFree(ctx, cm, cml->m68k_size);
            cm = 0;
        }
    }
    m68k_write32(ctx, ms + M68K_SCR_VIEWPORT + 4, cm);
}

/* dri_Pens and dri_Font point at native data: give the program a big-endian
   copy of the pen table (one per table, type 9) and a TextFont shadow */
static void m68k_drawinfo_extras(struct M68KEmuContext *ctx, ULONG md, struct DrawInfo *dri)
{
    ULONG pens = 0;
    UWORD n = 0, i;

    if (dri->dri_Pens)
    {
        n = dri->dri_NumPens > 64 ? 64 : dri->dri_NumPens;
        for (i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].native_ptr == dri->dri_Pens && ctx->shadow_map[i].type == 9)
                { pens = ctx->shadow_map[i].m68k_addr; break; }
        if (!pens && (pens = M68KEmu_HeapAlloc(ctx, (n + 1) * 2, 0)))
            shadow_register(ctx, pens, dri->dri_Pens, 9);
        if (pens)
        {
            for (i = 0; i < n; i++)
                m68k_write16(ctx, pens + i * 2, dri->dri_Pens[i]);
            m68k_write16(ctx, pens + n * 2, (UWORD)~0);
        }
    }
    m68k_write32(ctx, md + 4, pens);
    m68k_write32(ctx, md + 8, dri->dri_Font ? shadow_create_by_name(ctx, "TextFont", dri->dri_Font) : 0);
    /* the program's screens are 8-plane views of the display: a deeper
       dri_Depth has it fill more Planes[] than a BitMap holds */
    if (dri->dri_Depth > 8)
        m68k_write16(ctx, md + 12, 8);
}

/* A program that draws text itself reads the glyphs: tf_CharData (bitplane
   bytes, tf_Modulo per row), tf_CharLoc (offset << 16 | width per char),
   tf_CharSpace and tf_CharKern (words), for LoChar..HiChar plus the
   not-a-char glyph. Copy them into m68k memory once per font. */
#define SHADOW_GLYPHS   13
#define SHADOW_FONTNAME 15   /* 14 is SHADOW_OWNRP in m68kemu_thunks.c */

/* The name of a font in the program's memory: the ln_Name of the TextFont,
   for its shadow and for AskFont. A copy is found again by its content, so
   one name is one string however many sizes are open, and a font freed and
   allocated again at the same address gets its own name. The copies are
   kept in ctx->fontnames[], and past those as entries of type
   SHADOW_FONTNAME. 0 for a font without a name. */
ULONG m68k_font_name(struct M68KEmuContext *ctx, struct TextFont *tf)
{
    const char *s = tf ? (const char *)tf->tf_Message.mn_Node.ln_Name : NULL;
    size_t slen;
    ULONG naddr = 0, nlen;
    int free_slot = -1;

    if (!s || !s[0])
        return 0;
    for (int k = 0; k < 16; k++)
    {
        ULONG cn = ctx->fontnames[k];
        if (cn && cn < ctx->mem_size &&
            memchr(ctx->mem + cn, 0, ctx->mem_size - cn) &&
            strcmp((const char *)(ctx->mem + cn), s) == 0)
            return cn;
        if (!cn && free_slot < 0)
            free_slot = k;
    }
    for (UWORD j = 0; j < ctx->num_shadows; j++)
        if (ctx->shadow_map[j].type == SHADOW_FONTNAME)
        {
            ULONG cn = ctx->shadow_map[j].m68k_addr;
            if (cn && cn < ctx->mem_size &&
                memchr(ctx->mem + cn, 0, ctx->mem_size - cn) &&
                strcmp((const char *)(ctx->mem + cn), s) == 0)
                return cn;
        }
    slen = strnlen(s, ctx->mem_size);
    if (slen >= ctx->mem_size)
        return 0;
    nlen = (ULONG)slen + 1;
    if (!(naddr = M68KEmu_HeapAlloc(ctx, nlen, 0)))
        return 0;
    memcpy(ctx->mem + naddr, s, nlen);
    if (free_slot >= 0)
        ctx->fontnames[free_slot] = naddr;
    else if (!shadow_register(ctx, naddr, ctx->mem + naddr, SHADOW_FONTNAME))
    {
        M68KEmu_HeapFree(ctx, naddr, nlen);
        return 0;
    }
    return naddr;
}

static void m68k_textfont_extras(struct M68KEmuContext *ctx, ULONG mf, struct TextFont *tf)
{
    ULONG count, i, blk = 0, loc, space, kern, data, size;

    m68k_write32(ctx, mf + 10, m68k_font_name(ctx, tf));

    if (!tf->tf_CharLoc || tf->tf_HiChar < tf->tf_LoChar)
        return;
    count = (ULONG)tf->tf_HiChar - tf->tf_LoChar + 2;
    loc   = 0;
    space = loc + count * 4;
    kern  = space + count * 2;
    data  = kern + count * 2;
    size  = data + (tf->tf_CharData && tf->tf_Modulo > 0 ? (ULONG)tf->tf_Modulo * tf->tf_YSize : 0);

    for (UWORD j = 0; j < ctx->num_shadows; j++)
        if (ctx->shadow_map[j].native_ptr == tf->tf_CharLoc && ctx->shadow_map[j].type == SHADOW_GLYPHS)
            { blk = ctx->shadow_map[j].m68k_addr; break; }
    if (!blk)
    {
        if (!(blk = M68KEmu_HeapAlloc(ctx, size, MEMF_CLEAR)))
            return;
        if (!shadow_register(ctx, blk, tf->tf_CharLoc, SHADOW_GLYPHS))
        {
            M68KEmu_HeapFree(ctx, blk, size);
            return;
        }
        for (i = 0; i < count; i++)
        {
            m68k_write32(ctx, blk + loc + i * 4, ((ULONG *)tf->tf_CharLoc)[i]);
            if (tf->tf_CharSpace)
                m68k_write16(ctx, blk + space + i * 2, ((WORD *)tf->tf_CharSpace)[i]);
            if (tf->tf_CharKern)
                m68k_write16(ctx, blk + kern + i * 2, ((WORD *)tf->tf_CharKern)[i]);
        }
        if (size > data)
            memcpy(ctx->mem + blk + data, tf->tf_CharData, size - data);
    }
    m68k_write32(ctx, mf + 34, size > data ? blk + data : 0);
    m68k_write32(ctx, mf + 40, blk + loc);
    m68k_write32(ctx, mf + 44, tf->tf_CharSpace ? blk + space : 0);
    m68k_write32(ctx, mf + 48, tf->tf_CharKern ? blk + kern : 0);
}

/* One shadow per native structure: a program that asks again (every
   LockPubScreen) gets the same one, brought up to date. */
ULONG shadow_create(struct M68KEmuContext *ctx,
                    const struct M68KStructLayout *layout,
                    void *native)
{
    ULONG m = 0;

    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == native &&
            ctx->shadow_map[i].type == layout->shadow_type)
            { m = ctx->shadow_map[i].m68k_addr; break; }
    if (!m)
    {
        if (!(m = M68KEmu_HeapAlloc(ctx, layout->m68k_size, 0)))
            return 0;
        memset(ctx->mem + m, 0, layout->m68k_size);
        if (!shadow_register(ctx, m, native, layout->shadow_type)) {
            M68KEmu_HeapFree(ctx, m, layout->m68k_size);
            return 0;
        }
        if (!strcmp(layout->name, "Task") || !strcmp(layout->name, "Process"))
        {
            m68k_write16(ctx, m + M68K_TC_TRAPALLOC, M68K_DEFAULT_TRAPALLOC);
            m68k_write32(ctx, m + M68K_TC_TRAPCODE, M68KEMU_FAULT_STUB);
        }
    }
    {
        /* a library base keeps its m68k node: it is linked into the
           ExecBase lists and named in m68k memory */
        UBYTE node[14];
        BOOL lib = FALSE;

        for (int i = 0; i < ctx->num_libs; i++)
            if (ctx->libs[i].m68k_addr == m)
                lib = TRUE;
        if (lib)
            memcpy(node, ctx->mem + m, sizeof(node));
        sync_fields(ctx, layout->fields, m, native);
        if (lib)
            memcpy(ctx->mem + m, node, sizeof(node));
    }
    if (!strcmp(layout->name, "Screen"))
        m68k_screen_extras(ctx, m, (struct Screen *)native);
    else if (!strcmp(layout->name, "DrawInfo"))
        m68k_drawinfo_extras(ctx, m, (struct DrawInfo *)native);
    else if (!strcmp(layout->name, "TextFont"))
        m68k_textfont_extras(ctx, m, (struct TextFont *)native);
    return m;
}

void shadow_sync(struct M68KEmuContext *ctx,
                 const struct M68KStructLayout *layout,
                 ULONG m68k_addr, void *native)
{
    sync_fields(ctx, layout->fields, m68k_addr, native);
    /* Bridged blits do not have the original chipset's size limit. */
    if (layout->fields == shadow_fields_GfxBase)
        ctx->mem[m68k_addr + M68K_GB_CHIPREVBITS0] |= GFXF_BIG_BLITS;
}

void shadow_destroy(struct M68KEmuContext *ctx,
                    const struct M68KStructLayout *layout,
                    ULONG m68k_addr)
{
    if (layout && !strcmp(layout->name, "Screen"))
        shadow_remove(ctx, m68k_addr + M68K_SCR_LAYERINFO);   /* its embedded Layer_Info entry */
    shadow_remove(ctx, m68k_addr);
    M68KEmu_HeapFree(ctx, m68k_addr, layout->m68k_size);
}

/* True when m68k_addr is an embedded Process->pr_MsgPort registered inside a
   Process shadow (m68k_process_of) rather than a standalone HeapAlloc block. */
BOOL msgport_is_embedded_proc_port(const struct M68KEmuContext *ctx, ULONG m68k_addr)
{
    const struct M68KStructLayout *tl;
    ULONG proc_addr;

    if (m68k_addr < (ULONG)M68K_PR_MSGPORT)
        return FALSE;
    proc_addr = m68k_addr - (ULONG)M68K_PR_MSGPORT;
    if (!proc_addr)
        return FALSE;
    if (ctx->m68k_proc && proc_addr == ctx->m68k_proc)
        return TRUE;
    tl = shadow_find_layout("Task");
    if (!tl)
        return FALSE;
    for (UWORD k = 0; k < ctx->num_shadows; k++)
        if (ctx->shadow_map[k].type == tl->shadow_type &&
            ctx->shadow_map[k].m68k_addr == proc_addr)
            return TRUE;
    return FALSE;
}

/* Remove all native aliases and their names in the table AddPort() keeps
   for FindPort(). Free heap space only for standalone MsgPort shadows
   (layout->shadow_type), preserving
   embedded type-4 blocks, embedded Process->pr_MsgPort blocks, non-MsgPort
   shadows, and any guest address still referenced by another shadow entry. */
static void msgport_invalidate_aliases(struct M68KEmuContext *ctx,
                                       const struct M68KStructLayout *layout,
                                       struct MsgPort *native)
{
    for (UWORD i = 0; i < ctx->num_shadows; )
    {
        if (ctx->shadow_map[i].native_ptr == (void *)native)
        {
            ULONG alias_addr = ctx->shadow_map[i].m68k_addr;
            UWORD alias_type = ctx->shadow_map[i].type;
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            /* a port AddPort() named for FindPort() is not found any more */
            for (UWORD p = 0; p < sizeof(ctx->pubports) / sizeof(ctx->pubports[0]); p++)
                if (ctx->pubports[p] == alias_addr)
                    ctx->pubports[p] = 0;
            if (layout && alias_type == layout->shadow_type &&
                !msgport_is_embedded_proc_port(ctx, alias_addr))
            {
                BOOL still_mapped = FALSE;
                for (UWORD j = 0; j < ctx->num_shadows; j++)
                    if (ctx->shadow_map[j].m68k_addr == alias_addr)
                    {
                        still_mapped = TRUE;
                        break;
                    }
                if (!still_mapped)
                    M68KEmu_HeapFree(ctx, alias_addr, layout->m68k_size);
            }
        }
        else
        {
            i++;
        }
    }
}

/* Track a freshly created CreateMsgPort() native port as owned by this
   context. Drops any stale shadow_map[] entries left at a recycled native
   address (freeing stale standalone type-193 shadows while preserving
   embedded type-4 and Process->pr_MsgPort blocks), creates a fresh MsgPort
   shadow, and rolls back DeleteMsgPort() if tracking or shadow creation
   fails. */
ULONG m68k_msgport_own(struct M68KEmuContext *ctx, struct MsgPort *native)
{
    const struct M68KStructLayout *layout = shadow_find_layout("MsgPort");
    ULONG m;

    if (!native)
        return 0;
    if (!layout || ctx->num_owned_ports >= M68KEMU_MAX_OWNED_PORTS)
    {
        DeleteMsgPort(native);
        return 0;
    }
    msgport_invalidate_aliases(ctx, layout, native);
    m = shadow_create(ctx, layout, native);
    if (!m)
    {
        DeleteMsgPort(native);
        return 0;
    }
    /* The layout cannot translate the native list sentinels. A program
       can attach this port to a window and inspect the list directly. */
    m68k_write32(ctx, m + 20, m + 24);
    m68k_write32(ctx, m + 24, 0);
    m68k_write32(ctx, m + 28, m + 20);
    for (UWORD i = 0; i < ctx->num_owned_ports; i++)
        if (ctx->owned_ports[i] == native)
            return m;
    ctx->owned_ports[ctx->num_owned_ports++] = native;
    return m;
}

/* Destroy a CreateMsgPort()-owned native MsgPort referenced by m68k_port
   (either the original handle or a distinct MsgPort shadow alias such as from
   FindPort) and invalidate all its native aliases. Refuses foreign FindPort(),
   Process->pr_MsgPort, DOS handler ports, type-4 twin/UserPort, non-MsgPort
   shadows, NULL-native entries, and raw containment addresses. */
void m68k_msgport_destroy(struct M68KEmuContext *ctx, ULONG m68k_port)
{
    const struct M68KStructLayout *layout = shadow_find_layout("MsgPort");
    struct MsgPort *native = NULL;
    UWORD owned_idx = M68KEMU_MAX_OWNED_PORTS;

    if (!m68k_port || !layout)
        return;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m68k_port &&
            ctx->shadow_map[i].type == layout->shadow_type)
        {
            native = (struct MsgPort *)ctx->shadow_map[i].native_ptr;
            break;
        }
    if (!native)
        return;
    for (UWORD i = 0; i < ctx->num_owned_ports; i++)
        if (ctx->owned_ports[i] == native)
        {
            owned_idx = i;
            break;
        }
    if (owned_idx == M68KEMU_MAX_OWNED_PORTS)
        return;

    if (!m68k_devices_detach_port(ctx, native))
    {
        m68k_log(ctx, "DeleteMsgPort(%08lx) refused: device reply port still in use",
                 (unsigned long)m68k_port);
        return;
    }
    m68k_idcmp_delete(ctx, native);
    ctx->owned_ports[owned_idx] = ctx->owned_ports[--ctx->num_owned_ports];
    DeleteMsgPort(native);
    msgport_invalidate_aliases(ctx, layout, native);
}

/* ── Layout lookup by name ── */

const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    for (int i = 0; shadow_gen_layouts[i].name; i++) {
        if (strcmp(shadow_gen_layouts[i].name, name) == 0)
            return &shadow_gen_layouts[i];
    }
    return NULL;
}

/* ── Convenience: create shadow by struct name ── */

ULONG shadow_create_by_name(struct M68KEmuContext *ctx,
                            const char *struct_name, void *native)
{
    const struct M68KStructLayout *layout = shadow_find_layout(struct_name);
    if (!layout) {
        D(bug("[m68kemu] shadow_create_by_name: unknown struct '%s'\n", struct_name));
        return 0;
    }
    return shadow_create(ctx, layout, native);
}


/* ── m68k→native struct translation ── */

/* Convert m68k TagItem list (8 bytes per entry) to native (16 bytes on 64-bit).
   String-valued tags are resolved to host pointers.
   A caller can identify additional numeric tags for its own library.
   Caller must free_native_taglist / FreeVec the returned array. Returns NULL on failure. */
struct TagItem *m68k_to_native_taglist_typed(struct M68KEmuContext *ctx, ULONG m68k_addr,
                                          BOOL (*is_numeric)(ULONG tag))
{
    struct TagItem *ht;
    int n = 0, max = 256;
    ULONG p = m68k_addr, guard = 0;

    if (!m68k_addr) return NULL;
    ht = (struct TagItem *)AllocVec((max + 1) * sizeof(struct TagItem), MEMF_CLEAR);
    if (!ht) return NULL;

    while (p && n < max && guard++ < 2048)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);
        IPTR d = v;
        void *nat;

        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == TAG_IGNORE) { p += 8; continue; }

        /* Without the tag's type: an object the program got from a library
           (shadow or handle) maps to the native one; an address in the
           program's own heap or hunks is a pointer; small values and the
           known flag and display mode tags stay numbers. */
        if ((is_numeric && is_numeric(tag)) ||
            tag == WA_IDCMP || tag == WA_Flags || tag == SA_DisplayID || tag == SA_Overscan ||
            tag == BIDTAG_SourceID || tag == BIDTAG_MonitorID || tag == BIDTAG_DIPFMustHave || tag == BIDTAG_DIPFMustNotHave ||
            tag == ASLSM_InitialDisplayID || tag == ASLSM_PropertyFlags || tag == ASLSM_PropertyMask)
            d = v;
        else if (v >= M68KEMU_HANDLE_BASE && (nat = m68k_to_host_or_shadow(ctx, v)))
            d = (IPTR)nat;
        else if (v >= M68KEMU_HEAP_BASE && v < ctx->mem_size)
            d = M68KEmu_GuestValue(ctx, v, (IPTR)m68k_to_host_or_shadow(ctx, v));
        ht[n].ti_Tag = tag;
        ht[n].ti_Data = d;
        n++;
        p += 8;
    }
    ht[n].ti_Tag = TAG_DONE;
    return ht;
}

struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *ctx, ULONG m68k_addr)
{
    return m68k_to_native_taglist_typed(ctx, m68k_addr, NULL);
}

static BOOL asl_string_in_mem(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_in_mem(ctx, addr, 1) &&
           memchr(ctx->mem + addr, 0, ctx->mem_size - addr) != NULL;
}

/* Convert an m68k ASL tag list explicitly by tag type. For a FontRequester,
   pens tracks the effective pen-table addresses and maximum counts across
   AllocAslRequest() and later AslRequest() calls. */
struct TagItem *m68k_to_native_asl_taglist(struct M68KEmuContext *ctx, ULONG m68k_addr,
                                           struct M68KAslPenState *pens)
{
    struct TagItem *ht;
    int n = 0, max = 256;
    ULONG p = m68k_addr, guard = 0;
    ULONG max_front = pens ? pens->max_front : 32; /* native def_fontreq defaults */
    ULONG max_back = pens ? pens->max_back : 32;
    ULONG cur_front = pens ? pens->front_pens : 0;
    ULONG cur_back = pens ? pens->back_pens : 0;
    BOOL have_pens = FALSE;

    if (!m68k_addr) return NULL;
    ht = (struct TagItem *)AllocVec((max + 3) * sizeof(struct TagItem), MEMF_CLEAR);
    if (!ht) return NULL;

    while (p && n < max && guard++ < 2048)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);
        IPTR d = v;

        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == TAG_IGNORE) { p += 8; continue; }

        switch (tag)
        {
        /* Program hooks, 68k-layout struct/pointer-array tags (TextAttr,
           ModeList, CustomSMList), and host-endian sort-query out-pointers
           are never passed to native ASL. */
        case ASLFR_HookFunc:
        case ASLFR_FilterFunc:
        case ASLSM_FilterFunc:
        case ASLFR_IntuiMsgFunc:
        case ASLFR_TextAttr:
        case ASLFO_ModeList:
        case ASLSM_CustomSMList:
        case ASLFR_GetSortBy:
        case ASLFR_GetSortDrawers:
        case ASLFR_GetSortOrder:
            p += 8;
            continue;

        /* String and parsed-pattern tags: NULL stays NULL; a non-NULL program
           address is passed only when its NUL terminator lies inside
           program memory, otherwise the tag is dropped. */
        case ASLFR_TitleText:
        case ASLFR_InitialFile:
        case ASLFR_InitialDrawer:
        case ASLFR_InitialPattern: /* also ASLFO_InitialName */
        case ASLFR_PositiveText:
        case ASLFR_NegativeText:
        case ASLFR_PubScreenName:
        case ASLFR_RejectPattern:
        case ASLFR_AcceptPattern:
        case ASLFO_SampleText:
            if (v)
            {
                if (!asl_string_in_mem(ctx, v))
                {
                    p += 8;
                    continue;
                }
                d = M68KEmu_GuestValue(ctx, v, (IPTR)(ctx->mem + v));
            }
            break;

        /* Native object tags: NULL stays NULL; non-NULL must resolve through
           a handle or registered shadow, never raw program memory. */
        case ASLFR_Window:
        case ASLFR_Screen:
        case ASLFR_Locale:
            if (v)
            {
                void *nat = v >= M68KEMU_HANDLE_BASE
                            ? m68k_to_host_or_shadow(ctx, v)
                            : shadow_lookup(ctx, v);
                if (!nat)
                {
                    p += 8;
                    continue;
                }
                d = (IPTR)nat;
            }
            break;

        /* Byte arrays of pen numbers (no endianness conversion). Checked after
           scanning the list against the effective MaxFrontPen/MaxBackPen. */
        case ASLFO_FrontPens:
        case ASLFO_BackPens:
            have_pens = TRUE;
            d = v;
            break;

        case ASLFO_MaxFrontPen:
            max_front = (UWORD)v;
            d = v;
            break;

        case ASLFO_MaxBackPen:
            max_back = (UWORD)v;
            d = v;
            break;

        /* Numeric, boolean, flag, and UserData tags stay raw numbers
           regardless of value (so large dimensions or display IDs are never
           mistaken for program pointers). */
        case ASLFR_InitialLeftEdge:
        case ASLFR_InitialTopEdge:
        case ASLFR_InitialWidth:
        case ASLFR_InitialHeight:
        case ASLFO_InitialSize:
        case ASLFO_InitialStyle:
        case ASLFO_InitialFlags:
        case ASLFO_InitialFrontPen:
        case ASLFO_InitialBackPen:
        case ASLFO_MinHeight:
        case ASLFO_MaxHeight:
        case ASLFR_Flags1: /* also ASLFO_Flags */
        case ASLFR_Flags2:
        case ASLFR_PrivateIDCMP:
        case ASLFR_SleepWindow:
        case ASLFR_DoSaveMode: /* also ASLFO_DoFrontPen */
        case ASLFR_DoMultiSelect: /* also ASLFO_DoBackPen */
        case ASLFR_DoPatterns: /* also ASLFO_DoStyle */
        case ASLFR_DrawersOnly: /* also ASLFO_DoDrawMode */
        case ASLFO_FixedWidthOnly:
        case ASLFR_UserData:
        case ASLFO_InitialDrawMode:
        case ASLFR_RejectIcons:
        case ASLFR_FilterDrawers:
        case ASLSM_InitialDisplayID:
        case ASLSM_InitialDisplayWidth:
        case ASLSM_InitialDisplayHeight:
        case ASLSM_InitialDisplayDepth:
        case ASLSM_InitialOverscanType:
        case ASLSM_InitialAutoScroll:
        case ASLSM_InitialInfoOpened:
        case ASLSM_InitialInfoLeftEdge:
        case ASLSM_InitialInfoTopEdge:
        case ASLSM_DoWidth:
        case ASLSM_DoHeight:
        case ASLSM_DoDepth:
        case ASLSM_DoOverscanType:
        case ASLSM_DoAutoScroll:
        case ASLSM_PropertyFlags:
        case ASLSM_PropertyMask:
        case ASLSM_MinWidth:
        case ASLSM_MaxWidth:
        case ASLSM_MinHeight:
        case ASLSM_MaxHeight:
        case ASLSM_MinDepth:
        case ASLSM_MaxDepth:
        case ASLFR_SetSortBy:
        case ASLFR_SetSortDrawers:
        case ASLFR_SetSortOrder:
        case ASLFR_InitialShowVolumes:
        case ASLFR_PopToFront:
        case ASLFR_Activate:
        default:
            d = v;
            break;
        }
        ht[n].ti_Tag = tag;
        ht[n].ti_Data = d;
        n++;
        p += 8;
    }
    if (have_pens || cur_front || cur_back)
    {
        int out = 0;

        for (int i = 0; i < n; i++)
        {
            if (ht[i].ti_Tag == ASLFO_FrontPens || ht[i].ti_Tag == ASLFO_BackPens)
            {
                BOOL is_front = ht[i].ti_Tag == ASLFO_FrontPens;
                ULONG addr = (ULONG)ht[i].ti_Data;

                if (!addr)
                {
                    if (is_front)
                        cur_front = 0;
                    else
                        cur_back = 0;
                }
                else
                {
                    ULONG need = is_front ? max_front : max_back;

                    if (!m68k_in_mem(ctx, addr, need ? need : 1))
                        continue;
                    ht[i].ti_Data = M68KEmu_GuestValue(ctx, addr, (IPTR)(ctx->mem + addr));
                    if (is_front)
                        cur_front = addr;
                    else
                        cur_back = addr;
                }
            }
            ht[out++] = ht[i];
        }
        n = out;
        if (cur_front && !m68k_in_mem(ctx, cur_front, max_front ? max_front : 1))
        {
            ht[n].ti_Tag = ASLFO_FrontPens;
            ht[n].ti_Data = 0;
            n++;
            cur_front = 0;
        }
        if (cur_back && !m68k_in_mem(ctx, cur_back, max_back ? max_back : 1))
        {
            ht[n].ti_Tag = ASLFO_BackPens;
            ht[n].ti_Data = 0;
            n++;
            cur_back = 0;
        }
    }
    if (pens)
    {
        pens->front_pens = cur_front;
        pens->back_pens = cur_back;
        pens->max_front = (UWORD)max_front;
        pens->max_back = (UWORD)max_back;
    }
    ht[n].ti_Tag = TAG_DONE;
    return ht;
}

void free_native_taglist(struct TagItem *tags)
{
    if (tags) FreeVec(tags);
}

/* Translate an m68k struct to a native struct using a layout table.
   Allocates and returns a native struct. Caller must FreeMem it. */
void *m68k_to_native_struct(struct M68KEmuContext *ctx,
                            const char *struct_name, ULONG m68k_addr)
{
    const struct M68KStructLayout *layout = shadow_find_layout(struct_name);
    if (!layout || !m68k_addr) return NULL;

    /* Find native size from the gen table */
    ULONG native_size = 0;
    for (int i = 0; shadow_gen_layouts[i].name; i++) {
        if (strcmp(shadow_gen_layouts[i].name, struct_name) == 0) {
            /* We don't store native_size in the layout, estimate from last field */
            native_size = layout->m68k_size * 3; /* conservative overestimate */
            break;
        }
    }
    if (!native_size) return NULL;

    void *native = AllocMem(native_size, MEMF_CLEAR);
    if (!native) return NULL;

    /* Reverse sync: read m68k fields, write to native offsets */
    for (const struct M68KFieldMap *f = layout->fields; f->type != SF_END; f++) {
        UBYTE *dst = (UBYTE *)native + f->native_off;
        switch (f->type) {
        case SF_BYTE:
            *dst = ctx->mem[m68k_addr + f->m68k_off];
            break;
        case SF_WORD:
            *(UWORD *)dst = m68k_read16(ctx, m68k_addr + f->m68k_off);
            break;
        case SF_LONG:
            *(ULONG *)dst = m68k_read32(ctx, m68k_addr + f->m68k_off);
            break;
        case SF_PTR: {
            ULONG mptr = m68k_read32(ctx, m68k_addr + f->m68k_off);
            if (mptr)
                *(void **)dst = m68k_to_host_or_shadow(ctx, mptr);
            break;
        }
        }
    }
    return native;
}

/* ── ExecBase shadow init ── */

/* IDNestCnt and TDNestCnt of the program's ExecBase show its own Disable()
   and Forbid() nesting, -1 when there is none. Inside the emulator a
   Disable() also counts as a Forbid(); the program sees the two apart. */
static void m68k_nest_counts_at(struct M68KEmuContext *ctx, ULONG m68k_base)
{
    LONG forbid = ctx->forbid - ctx->disable;

    if (forbid < 0)
        forbid = 0;
    ctx->mem[m68k_base + M68K_EXECBASE_IDNESTCNT] = (UBYTE)(ctx->disable - 1);
    ctx->mem[m68k_base + M68K_EXECBASE_TDNESTCNT] = (UBYTE)(forbid - 1);
}

void m68k_nest_counts(struct M68KEmuContext *ctx)
{
    if (ctx->m68k_sysbase && ctx->mem)
        m68k_nest_counts_at(ctx, ctx->m68k_sysbase);
}

/* What exec keeps for one CPU or for its scheduler alone is not in the
   native SysBase of an SMP build, and its interrupt, port, task and
   semaphore lists are guarded by locks the program never takes. None of
   that is taken from the native ExecBase: the five lists are empty lists
   in the program's memory, and the scheduler fields hold values the
   emulator owns. FindName() on PortList and SemaphoreList goes through
   FindPort() and FindSemaphore(), which take the locks (see the FindName
   thunk). */
static void m68k_execbase_private(struct M68KEmuContext *ctx, ULONG m68k_base)
{
    static const struct { UWORD off; UBYTE type; } lists[] =
    {
        { M68K_EXECBASE_INTRLIST,      NT_INTERRUPT },
        { M68K_EXECBASE_PORTLIST,      NT_MSGPORT },
        { M68K_EXECBASE_TASKREADY,     NT_TASK },
        { M68K_EXECBASE_TASKWAIT,      NT_TASK },
        { M68K_EXECBASE_SEMAPHORELIST, NT_SEMAPHORE },
    };

    for (int i = 0; i < 5; i++)
    {
        ULONG l = m68k_base + lists[i].off;

        m68k_write32(ctx, l + 0, l + 4);        /* lh_Head: the tail node */
        m68k_write32(ctx, l + 4, 0);            /* lh_Tail */
        m68k_write32(ctx, l + 8, l);            /* lh_TailPred: the head node */
        ctx->mem[l + 12] = lists[i].type;
        ctx->mem[l + 13] = 0;
    }
    m68k_write32(ctx, m68k_base + M68K_EXECBASE_IDLECOUNT, 0);
    m68k_write32(ctx, m68k_base + M68K_EXECBASE_DISPCOUNT, 0);
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_QUANTUM, 4);    /* exec's time slice, in ticks */
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_ELAPSED, 4);
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_SYSFLAGS, 0);
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_ATTNRESCHED, 0);
    m68k_nest_counts_at(ctx, m68k_base);
}

/* Name a library, device or resource base and add it to its ExecBase list */
void m68k_publish_base(struct M68KEmuContext *ctx, ULONG base, const char *name)
{
    ULONG len, mname, list, pred;
    UBYTE type;

    if (!base || !name || !name[0] || !ctx->lists_base)
        return;
    len = strlen(name);
    if (len > 9 && !strcmp(name + len - 7, ".device"))
        list = M68K_EXECBASE_DEVICELIST, type = NT_DEVICE;
    else if (len > 9 && !strcmp(name + len - 9, ".resource"))
        list = M68K_EXECBASE_RESOURCELIST, type = NT_RESOURCE;
    else
        list = M68K_EXECBASE_LIBLIST, type = NT_LIBRARY;
    list += ctx->lists_base;

    mname = m68k_read32(ctx, base + 10);
    if (!(mname >= M68KEMU_HEAP_BASE && mname < ctx->mem_size) &&
        (mname = M68KEmu_HeapAlloc(ctx, len + 1, 0)))
    {
        memcpy(ctx->mem + mname, name, len + 1);
        m68k_write32(ctx, base + 10, mname);
    }
    ctx->mem[base + 8] = type;

    pred = m68k_read32(ctx, list + 8);                  /* AddTail */
    m68k_write32(ctx, base + 0, list + 4);
    m68k_write32(ctx, base + 4, pred);
    m68k_write32(ctx, pred, base);
    m68k_write32(ctx, list + 8, base);
}

ULONG shadow_init_execbase(struct M68KEmuContext *ctx, ULONG m68k_base, void *native_sysbase)
{
    const struct M68KStructLayout *layout = shadow_find_layout("ExecBase");
    if (!layout) return 0;

    shadow_register(ctx, m68k_base, native_sysbase, layout->shadow_type);
    /* AttnFlags has no native row. M68KEmu_Execute sets it after CPU selection. */
    sync_fields(ctx, layout->fields, m68k_base, native_sysbase);

    /* Classic AmigaOS reserves TRAP #15 (bit 15) in TaskTrapAlloc; AROS
       leaves native SysBase->TaskTrapAlloc at 0 and the row is unmapped. */
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_TASKTRAPALLOC, M68K_DEFAULT_TRAPALLOC);

    /* VBlankFrequency (530) and PowerSupplyFrequency (531): the emulator's
       vertical blank runs at 50 Hz; programs divide by these to turn ticks
       into seconds */
    ctx->mem[m68k_base + 530] = 50;
    ctx->mem[m68k_base + 531] = 50;

    /* TaskTrapCode (304) has no layout row because the native field holds
       AROS's host handler; point 68k code at the fault stub so handlers
       that chain to the default land there instead of address 0. */
    m68k_write32(ctx, m68k_base + M68K_EXECBASE_TASKTRAPCODE, M68KEMU_FAULT_STUB);

    /* Override ThisTask — create a Process shadow in containment space.
       The synced value is a truncated native pointer, unusable by m68k code. */
    {
        struct Task *task = FindTask(NULL);
        ULONG m68k_proc = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_PROCESS, 0); /* m68k Process size */
        const struct M68KStructLayout *tl = shadow_find_layout("Task");

        /* a Process that is not in the registry could not keep what belongs
           to it: then there is none, as when there is no memory for it */
        if (m68k_proc && (!tl || !shadow_register(ctx, m68k_proc, task, tl->shadow_type)))
        {
            M68KEmu_HeapFree(ctx, m68k_proc, M68K_SIZEOF_PROCESS);
            m68k_proc = 0;
        }
        if (m68k_proc)
        {
            shadow_sync(ctx, tl, m68k_proc, task);
            /* tc_TrapAlloc, tc_TrapAble, tc_TrapData, tc_TrapCode and
               tc_UserData are the program's own and no layout row writes
               them: initialize them explicitly in a block the heap does not
               clear. Classic AmigaOS starts tc_TrapAlloc at 0x8000 with
               TRAP #15 reserved (on AROS tc_UnionETask holds the native
               ETask pointer under TF_ETASK). tc_TrapCode starts at the fault
               stub so chaining to the default stops cleanly instead of
               jumping to address 0 */
            m68k_write16(ctx, m68k_proc + M68K_TC_TRAPALLOC, M68K_DEFAULT_TRAPALLOC);
            m68k_write16(ctx, m68k_proc + M68K_TC_TRAPABLE, 0);
            m68k_write32(ctx, m68k_proc + M68K_TC_TRAPDATA, 0);
            m68k_write32(ctx, m68k_proc + M68K_TC_TRAPCODE, M68KEMU_FAULT_STUB);
            m68k_write32(ctx, m68k_proc + M68K_TC_USERDATA, 0);
            m68k_task_stack(ctx, m68k_proc, task);
            /* Set pr_CLI if running from CLI — build a real m68k CLI struct */
            if (task->tc_Node.ln_Type == NT_PROCESS)
            {
                struct Process *proc = (struct Process *)task;
                if (proc->pr_CLI)
                {
                    ULONG m68k_cli = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_CLI, 0);
                    if (m68k_cli)
                    {
                        /* pr_CLI is a BPTR (address >> 2) */
                        m68k_write32(ctx, m68k_proc + M68K_PR_CLI, m68k_cli >> 2);
                        /* cli_DefaultStack */
                        m68k_write32(ctx, m68k_cli + M68K_CLI_DEFAULTSTACK, 4096);
                        /* cli_Module: the program's segment link */
                        m68k_write32(ctx, m68k_cli + M68K_CLI_MODULE, ctx->seg_start ? ((ctx->seg_start - 4) >> 2) : 1);
                        /* cli_CommandName — BPTR to BCPL string */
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
                m68k_process_windowptr(ctx, m68k_proc, proc);
                ctx->m68k_proc = m68k_proc;
                m68k_process_port(ctx, m68k_proc, task);
                /* pr_Arguments (offset 204) */
                if (ctx->m68k_argptr)
                    m68k_write32(ctx, m68k_proc + M68K_PR_ARGUMENTS, ctx->m68k_argptr);
                m68k_process_streams(ctx, m68k_proc, task);
            }
            m68k_write32(ctx, m68k_base + M68K_EXECBASE_THISTASK, m68k_proc);
        }
    }

    /* Library node fields */
    struct Library *lib = (struct Library *)native_sysbase;
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_LIBVERSION, lib->lib_Version);
    m68k_write16(ctx, m68k_base + M68K_EXECBASE_LIBREVISION, lib->lib_Revision);

    /* ex_EClockFrequency is what ReadEClock() counts at; AROS leaves the
       field 0 where the E clock is no CIA */
    {
        ULONG freq = 0;

        m68k_eclock_now(ctx, &freq);
        if (freq)
            m68k_write32(ctx, m68k_base + 568, freq);
    }

    /* exec's ID string lives in the Kickstart ROM: programs find the ROM
       (and its version) from where lib_IdString points */
    if (lib->lib_IdString)
    {
        ULONG id = M68KEMU_ROM_BASE + 0x100;
        ULONG len = strnlen((const char *)lib->lib_IdString, 79);

        memcpy(ctx->mem + id, lib->lib_IdString, len);
        ctx->mem[id + len] = 0;
        m68k_write32(ctx, m68k_base + 24, id);
    }

    /* MemList: a MemHeader per heap region, Fast RAM first (higher
       priority), each one's chunks the region's free list */
    {
        static const struct { const char *name; UWORD attrs; BYTE pri; int rgn; } mem[] =
        {
            { "expansion fast memory", MEMF_PUBLIC | MEMF_FAST | MEMF_LOCAL | MEMF_KICK, 0, RGN_FAST },
            { "chip memory", MEMF_PUBLIC | MEMF_CHIP | MEMF_LOCAL | MEMF_24BITDMA | MEMF_KICK, -10, RGN_CHIP },
        };
        ULONG ml = m68k_base + M68K_EXECBASE_MEMLIST, pred = ml;

        m68k_write32(ctx, ml + 4, 0);                                   /* lh_Tail */
        ctx->mem[ml + 12] = NT_MEMORY;
        for (int i = 0; i < 2; i++)
        {
            struct M68KHeapRegion *r = &ctx->rgn[mem[i].rgn];
            ULONG len = strlen(mem[i].name) + 1;
            ULONG mh = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_MEMHEADER + len,
                                         MEMF_CLEAR | (mem[i].rgn == RGN_CHIP ? MEMF_CHIP : MEMF_FAST));

            if (!mh)
                continue;
            memcpy(ctx->mem + mh + M68K_SIZEOF_MEMHEADER, mem[i].name, len);
            ctx->mem[mh + 8] = NT_MEMORY;
            ctx->mem[mh + 9] = (UBYTE)mem[i].pri;
            m68k_write32(ctx, mh + 10, mh + M68K_SIZEOF_MEMHEADER);     /* ln_Name */
            m68k_write16(ctx, mh + M68K_MH_ATTRIBUTES, mem[i].attrs);
            m68k_write32(ctx, mh + M68K_MH_LOWER, r->start);
            m68k_write32(ctx, mh + M68K_MH_UPPER, r->end);
            /* AddTail */
            m68k_write32(ctx, mh + 0, ml + 4);
            m68k_write32(ctx, mh + 4, pred);
            m68k_write32(ctx, pred == ml ? ml : pred, mh);
            m68k_write32(ctx, ml + 8, mh);
            pred = mh;
            r->mh = mh;
            m68k_write32(ctx, mh + M68K_MH_FIRST, r->free);
            m68k_write32(ctx, mh + M68K_MH_FREE, r->avail);
        }
    }

    /* LibList, DeviceList and ResourceList hold the program's own bases,
       exec first, so a program walking them finds what it can open */
    {
        static const UWORD lists[] = { M68K_EXECBASE_LIBLIST, M68K_EXECBASE_DEVICELIST, M68K_EXECBASE_RESOURCELIST };
        static const UBYTE types[] = { NT_LIBRARY, NT_DEVICE, NT_RESOURCE };

        for (int i = 0; i < 3; i++)
        {
            ULONG l = m68k_base + lists[i];
            m68k_write32(ctx, l + 0, l + 4);
            m68k_write32(ctx, l + 4, 0);
            m68k_write32(ctx, l + 8, l);
            ctx->mem[l + 12] = types[i];
        }
        ctx->lists_base = m68k_base;
        for (int i = 0; i < ctx->num_libs; i++)
            m68k_publish_base(ctx, ctx->libs[i].m68k_addr, ctx->libs[i].name);
    }

    /* The lists and fields that are not the program's to see on an SMP
       build: nothing of them comes from the native ExecBase */
    m68k_execbase_private(ctx, m68k_base);

    return m68k_base;
}

/* Public devices/conunit.h, 68k offsets in m68k_offsets.txt. The generic
   layout omits arrays and treats pointers as LONGs on 32-bit hosts. Keep
   this one-way copy on the open, outside the generic pointer table. */
#define M68K_CONUNIT_SIZE 296
void m68k_console_unit_out(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    if (m->copy_owner)
        m = m->copy_owner;
    if (!m->console_window || !m->open_unit)
        return; /* library unit or open still in progress */
    const ULONG a = m->open_unit;
    const struct ConUnit *u = (const struct ConUnit *)m->native->io_Unit;
    UBYTE *p = ctx->mem + a;

    /* No usable port, keymap, obsolete fields or native font pointer. */
    memset(p, 0, M68K_CONUNIT_SIZE);
    m68k_write32(ctx, a + 34, m->console_window_addr);
    m68k_write16(ctx, a + 38, u->cu_XCP);
    m68k_write16(ctx, a + 40, u->cu_YCP);
    m68k_write16(ctx, a + 42, u->cu_XMax);
    m68k_write16(ctx, a + 44, u->cu_YMax);
    m68k_write16(ctx, a + 46, u->cu_XRSize);
    m68k_write16(ctx, a + 48, u->cu_YRSize);
    m68k_write16(ctx, a + 50, u->cu_XROrigin);
    m68k_write16(ctx, a + 52, u->cu_YROrigin);
    m68k_write16(ctx, a + 54, u->cu_XRExtant);
    m68k_write16(ctx, a + 56, u->cu_YRExtant);
    m68k_write16(ctx, a + 58, u->cu_XMinShrink);
    m68k_write16(ctx, a + 60, u->cu_YMinShrink);
    m68k_write16(ctx, a + 62, u->cu_XCCP);
    m68k_write16(ctx, a + 64, u->cu_YCCP);
    for (ULONG i = 0; i < MAXTABS && i < 80; i++)
        m68k_write16(ctx, a + 98 + 2 * i, u->cu_TabStops[i]);
    p[258] = u->cu_Mask;
    p[259] = u->cu_FgPen;
    p[260] = u->cu_BgPen;
    p[261] = u->cu_AOLPen;
    p[262] = u->cu_DrawMode;
    memcpy(p + 268, u->cu_Minterms, sizeof(u->cu_Minterms));
    p[280] = u->cu_AlgoStyle;
    p[281] = u->cu_TxFlags;
    m68k_write16(ctx, a + 282, u->cu_TxHeight);
    m68k_write16(ctx, a + 284, u->cu_TxWidth);
    m68k_write16(ctx, a + 286, u->cu_TxBaseline);
    m68k_write16(ctx, a + 288, u->cu_TxSpacing);
    for (ULONG i = 0; i < sizeof(u->cu_Modes) && i < 3; i++)
        p[290 + i] = u->cu_Modes[i];
    for (ULONG i = 0; i < sizeof(u->cu_RawEvents) && i < M68K_CONUNIT_SIZE - 293; i++)
        p[293 + i] = u->cu_RawEvents[i];
}

BOOL m68k_console_unit_create(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    if (!m->native->io_Unit || m->native->io_Unit == (struct Unit *)(SIPTR)-1)
        return FALSE;
    m->open_unit = M68KEmu_HeapAlloc(ctx, M68K_CONUNIT_SIZE, 0);
    if (!m->open_unit)
        return FALSE;
    ctx->num_console_units++;
    m68k_console_unit_out(ctx, m);
    return TRUE;
}

void m68k_console_unit_free(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    M68KEmu_HeapFree(ctx, m->open_unit, M68K_CONUNIT_SIZE);
    m->open_unit = 0;
    ctx->num_console_units--;
}

void m68k_console_refresh(struct M68KEmuContext *ctx)
{
    if (!ctx->num_console_units)
        return;
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].native && ctx->ioreqs[i].console_window)
            m68k_console_unit_out(ctx, &ctx->ioreqs[i]);
}

static BOOL is_window_shadow(UWORD type)
{
    /* Intuition's manual Window shadows use type 1. */
    return type == 1 || type == shadow_find_layout("Window")->shadow_type;
}

APTR m68k_windowptr_in(struct M68KEmuContext *ctx, ULONG mwin)
{
    if (mwin == 0xffffffff)
        return (APTR)(SIPTR)-1;
    if (mwin)
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].m68k_addr == mwin)
                return is_window_shadow(ctx->shadow_map[i].type) ? ctx->shadow_map[i].native_ptr : NULL;
    /* DOS uses its default screen when there is no Window in this context. */
    return NULL;
}

/* Initialize the guest field once so later writes by the program survive. */
void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc)
{
    APTR window = proc->pr_WindowPtr;
    ULONG mwin = 0;

    if (window == (APTR)(SIPTR)-1)
        mwin = 0xffffffff;
    else if (window)
        for (UWORD i = 0; i < ctx->num_shadows; i++)
            if (ctx->shadow_map[i].native_ptr == window && is_window_shadow(ctx->shadow_map[i].type))
            {
                mwin = ctx->shadow_map[i].m68k_addr;
                break;
            }
    m68k_write32(ctx, mproc + M68K_PR_WINDOWPTR, mwin);
}

/* A program sets pr_WindowPtr in its Process to choose where DOS puts its
   requesters, -1 for none. DOS reads it from the native process, so the
   value goes there before each library call: -1 and 0 as they are, a
   window as its native window. */
void m68k_sync_windowptr(struct M68KEmuContext *ctx)
{
    struct Process *me;
    ULONG v;

    if (!ctx->m68k_proc)
        return;
    v = m68k_read32(ctx, ctx->m68k_proc + M68K_PR_WINDOWPTR);
    if (v == ctx->windowptr)
        return;
    ctx->windowptr = v;
    me = (struct Process *)FindTask(NULL);
    if (me->pr_Task.tc_Node.ln_Type != NT_PROCESS)
        return;
    if (!ctx->windowptr_set)
    {
        ctx->windowptr_native = me->pr_WindowPtr;
        ctx->windowptr_set = TRUE;
    }
    if (v == 0xffffffff)
        me->pr_WindowPtr = (APTR)-1;
    else if (v == 0)
        me->pr_WindowPtr = NULL;
    else
        me->pr_WindowPtr = shadow_lookup(ctx, v);
}

void m68k_restore_windowptr(struct M68KEmuContext *ctx)
{
    struct Process *me = (struct Process *)FindTask(NULL);

    if (ctx->windowptr_set && me->pr_Task.tc_Node.ln_Type == NT_PROCESS)
        me->pr_WindowPtr = ctx->windowptr_native;
    ctx->windowptr_set = FALSE;
    ctx->windowptr = 0;
}
