/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C ABI shared between the extracted GIL/Forbid/Disable unit and the C++
    Moira multi-task engine-busy regression fixture.
*/
#ifndef M68KEMU_TEST_ENGINE_BUSY_NATIVE_H
#define M68KEMU_TEST_ENGINE_BUSY_NATIVE_H

#include "m68kemu_intern.h"

#ifdef __cplusplus
extern "C" {
#endif

struct Task *engine_busy_find_task(CONST_STRPTR name);
ULONG engine_busy_wait(ULONG mask);
void engine_busy_signal(struct Task *task, ULONG mask);
void engine_busy_forbid(void);
void engine_busy_permit(void);
void engine_busy_delay(ULONG ticks);
void engine_busy_gil_switch_task(struct M68KEmuContext *ctx);
void engine_busy_removal_log(struct M68KEmuContext *ctx, const char *fmt, ...);

IPTR engine_busy_thunk_Forbid(struct M68KEmuContext *ctx, void *cpu);
IPTR engine_busy_thunk_Disable(struct M68KEmuContext *ctx, void *cpu);
IPTR engine_busy_thunk_Enable(struct M68KEmuContext *ctx, void *cpu);
IPTR engine_busy_thunk_Permit(struct M68KEmuContext *ctx, void *cpu);
IPTR engine_busy_thunk_Cause(struct M68KEmuContext *ctx, void *cpu);
IPTR engine_busy_thunk_RemTask(struct M68KEmuContext *ctx, void *cpu);
IPTR engine_busy_thunk_WaitPort(struct M68KEmuContext *ctx, void *cpu);

IPTR engine_busy_thunk_AllocEntry(struct M68KEmuContext *ctx, void *cpu);
void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);

#ifdef __cplusplus
}
#endif

#endif
