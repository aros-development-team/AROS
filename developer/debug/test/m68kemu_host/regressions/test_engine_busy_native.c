/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Compile the extracted production GIL, engine-busy wait, nesting count,
    and Forbid/Disable/Enable/Permit/Cause thunk functions as C11.
*/
#include <aros/debug.h>
#include <devices/audio.h>
#include <exec/memory.h>
#include <exec/tasks.h>

#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"
#include "config.inc"
#include "test_engine_busy_native.h"

#define M68KEMU_HOST_CUSTOM_IO
#include <proto/exec.h>

#undef FindTask
#define FindTask(name) engine_busy_find_task(name)
#define Wait(mask) engine_busy_wait(mask)
#define Signal(task, mask) engine_busy_signal(task, mask)
#define Forbid() engine_busy_forbid()
#define Permit() engine_busy_permit()
#define Delay(ticks) engine_busy_delay(ticks)
#define gil_switch_task(ctx) engine_busy_gil_switch_task(ctx)

#include "nesting.inc"
#include "gil.inc"
#define m68k_log engine_busy_removal_log
#include "removal.inc"
#undef m68k_log

void m68k_window_flags_in(struct M68KEmuContext *ctx) { (void)ctx; }

ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, APTR native)
{
    (void)ctx;
    (void)native;
    return 0;
}

static struct Message *WaitPort(struct MsgPort *port)
{
    (void)port;
    abort();
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "thunks.inc"
BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{ (void)ctx; (void)port; return FALSE; }
static ULONG idcmp_head(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL take)
{ (void)ctx; (void)port; (void)take; return 0; }

#include "waitport.inc"
static struct MsgPort *CreateMsgPort(void) { return NULL; }
#include "ports.inc"
#pragma GCC diagnostic pop

IPTR engine_busy_thunk_Forbid(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_Forbid(ctx, cpu);
}

IPTR engine_busy_thunk_Disable(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_Disable_m(ctx, cpu);
}

IPTR engine_busy_thunk_Enable(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_Enable_m(ctx, cpu);
}

IPTR engine_busy_thunk_Permit(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_Permit(ctx, cpu);
}

IPTR engine_busy_thunk_Cause(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_Cause(ctx, cpu);
}

IPTR engine_busy_thunk_RemTask(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_RemTask_m(ctx, cpu);
}

IPTR engine_busy_thunk_WaitPort(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_WaitPort(ctx, cpu);
}

IPTR engine_busy_thunk_AllocEntry(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_AllocEntry_m(ctx, cpu);
}
