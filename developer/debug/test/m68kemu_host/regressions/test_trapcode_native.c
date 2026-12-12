/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Compile the extracted Task shadow, Process projection and task-state paths
    as C so the Moira trapcode test exercises the real code.
*/
#define _POSIX_C_SOURCE 200809L
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
struct Screen;
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"
#include "test_trapcode_native.h"
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <string.h>

static int dirty_heap_mode = 0;

void trapcode_set_dirty_heap(int dirty)
{
    dirty_heap_mode = dirty;
}

#undef FindTask
static struct Task *FindTask(CONST_STRPTR name)
{
    (void)name;
    return m68kemu_host_task;
}

static void Forbid(void) {}
static void Permit(void) {}

static void AddTail(struct List *list, struct Node *node)
{
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    node->ln_Pred = list->lh_TailPred;
    list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}

static ULONG trapcode_heap_alloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = M68KEmu_HeapAlloc(ctx, size, flags);
    if (addr && dirty_heap_mode && !(flags & MEMF_CLEAR))
        memset(ctx->mem + addr, 0xA5, size);
    return addr;
}

static const struct { unsigned off, size; } task_rows[] = {
#include "task-rows.inc"
};

static const struct { unsigned off, size; } execbase_rows[] = {
#include "execbase-rows.inc"
};

static const struct M68KFieldMap execbase_fields_tag[1] = { { 0, 0, SF_END, 0, 0, NULL } };
static struct M68KStructLayout task_layout_storage = { "Task", 92, 258, NULL };
static struct M68KStructLayout port_layout_storage = { "MsgPort", 34, 193, NULL };
static struct M68KStructLayout execbase_layout_storage = { "ExecBase", 632, 110, execbase_fields_tag };

const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    if (!name)
        return NULL;
    if (!strcmp(name, "Task"))
        return &task_layout_storage;
    if (!strcmp(name, "MsgPort"))
        return &port_layout_storage;
    if (!strcmp(name, "ExecBase"))
        return &execbase_layout_storage;
    return NULL;
}

int trapcode_task_row_has(unsigned off)
{
    for (unsigned i = 0; i < sizeof(task_rows) / sizeof(task_rows[0]); i++)
        if (task_rows[i].off == off)
            return 1;
    return 0;
}

int trapcode_execbase_row_has(unsigned off)
{
    for (unsigned i = 0; i < sizeof(execbase_rows) / sizeof(execbase_rows[0]); i++)
        if (execbase_rows[i].off == off)
            return 1;
    return 0;
}

static void sync_fields(struct M68KEmuContext *ctx,
                        const struct M68KFieldMap *fields,
                        ULONG m68k_base, void *native)
{
    (void)native;
    if (fields == execbase_fields_tag)
    {
        for (unsigned i = 0; i < sizeof(execbase_rows) / sizeof(execbase_rows[0]); i++)
            memset(ctx->mem + m68k_base + execbase_rows[i].off, 0, execbase_rows[i].size);
    }
}

void shadow_sync(struct M68KEmuContext *ctx,
                 const struct M68KStructLayout *layout,
                 ULONG m68k_addr, void *native)
{
    (void)native;
    if (!layout || layout != &task_layout_storage)
        return;
    /* Match sync_fields() on a Task: every field with a layout row is written
       from native (unmapped native pointers such as Exec_TrapHandler write 0),
       while fields without a row stay untouched. */
    for (unsigned i = 0; i < sizeof(task_rows) / sizeof(task_rows[0]); i++)
        memset(ctx->mem + m68k_addr + task_rows[i].off, 0, task_rows[i].size);
}

void m68k_process_streams(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    (void)ctx;
    (void)mproc;
    (void)task;
}

void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc)
{
    (void)ctx;
    (void)mproc;
    (void)proc;
}

void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    (void)ctx;
    (void)mproc;
    (void)task;
}

void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    (void)ctx;
    (void)mproc;
    (void)task;
}

void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG shadow)
{
    if (!ctx->m68k_sysbase || !ctx->mem)
        return;
    m68k_write32(ctx, ctx->m68k_sysbase + M68K_EXECBASE_THISTASK, shadow);
    ctx->this_task = task;
}

void m68k_chipset_wake_waiters(struct M68KEmuContext *ctx)
{
    (void)ctx;
}

#define ForeachNode(list, entry) \
    for (struct MinNode *link = (list)->mlh_Head; \
         link->mln_Succ && ((entry) = (void *)link); \
         link = link->mln_Succ)
#include "tasks.inc"
#undef ForeachNode

#include "task-stack.inc"

#define M68KEmu_HeapAlloc trapcode_heap_alloc
#include "process.inc"
#include "initial.inc"
#undef M68KEmu_HeapAlloc

static int native_execbase_dummy;

void trapcode_initial_execbase_projection(struct M68KEmuContext *ctx, ULONG m68k_base)
{
    initial_execbase_projection(ctx, m68k_base, &native_execbase_dummy);
}

IPTR trapcode_thunk_FindTask(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_FindTask(ctx, cpu);
}

ULONG trapcode_shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type)
{
    return shadow_register(ctx, m68k_addr, native, type);
}

void *trapcode_shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr)
{
    return shadow_lookup(ctx, m68k_addr);
}

ULONG trapcode_process_of(struct M68KEmuContext *ctx, struct Task *task)
{
    return m68k_process_of(ctx, task);
}
