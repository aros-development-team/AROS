/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#ifndef TEST_TRAPCODE_NATIVE_H
#define TEST_TRAPCODE_NATIVE_H

#include <exec/types.h>

struct M68KEmuContext;
struct Task;

#ifdef __cplusplus
extern "C" {
#endif

extern struct Task *m68kemu_host_task;

void trapcode_set_dirty_heap(int dirty);
int trapcode_task_row_has(unsigned off);
int trapcode_execbase_row_has(unsigned off);
void trapcode_initial_execbase_projection(struct M68KEmuContext *ctx, ULONG m68k_base);
IPTR trapcode_thunk_FindTask(struct M68KEmuContext *ctx, void *cpu);
ULONG trapcode_shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);
void *trapcode_shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);
ULONG trapcode_process_of(struct M68KEmuContext *ctx, struct Task *task);
ULONG m68k_task_shadow(struct M68KEmuContext *ctx, struct Task *task);
struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task);
struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx);
void m68k_ts_main(struct M68KEmuContext *ctx);
void m68k_chipset_wake_waiters(struct M68KEmuContext *ctx);

#ifdef __cplusplus
}
#endif
#endif
