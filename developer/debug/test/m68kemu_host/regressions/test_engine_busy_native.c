/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Compile the extracted production GIL, engine-busy wait, nesting count,
    and Forbid/Disable/Enable/Permit/Cause thunk functions as C11.
*/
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
#define gil_switch_task(ctx) engine_busy_gil_switch_task(ctx)

#include "nesting.inc"
#include "gil.inc"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "thunks.inc"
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
