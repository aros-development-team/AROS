/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Compile the extracted task and device paths as C. The Moira fixture
    supplies the clock, native I/O and signal operations across a C ABI.
*/
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"
#include "test_child_irq_native.h"
#include <assert.h>
#include <devices/audio.h>
#include <devices/input.h>
#include <devices/timer.h>
#include <exec/errors.h>
#include <exec/memory.h>
#include <proto/alib.h>

#define M68KEMU_HOST_CUSTOM_IO
#include <proto/exec.h>

static void Forbid(void) {}
static void Permit(void) {}

static void AddTail(struct List *list, struct Node *node)
{
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    node->ln_Pred = list->lh_TailPred;
    list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}

static void window_flags_in(struct M68KEmuContext *ctx) {}
void m68k_console_refresh(struct M68KEmuContext *ctx) { assert(!ctx->num_console_units); }
static void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{ (void)ctx; (void)mproc; (void)task; }

#define ForeachNode(list, entry) \
    for (struct MinNode *link = (list)->mlh_Head; \
         link->mln_Succ && ((entry) = (void *)link); \
         link = link->mln_Succ)
const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return NULL;
}

void m68k_exec_detach(struct M68KEmuContext *ctx, struct Task *task)
{
    (void)ctx;
    (void)task;
    assert(0);
}

BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{ (void)ctx; (void)port; return FALSE; }
static void idcmp_publish(struct M68KEmuContext *ctx) { (void)ctx; }

#include "wait.inc"
#undef ForeachNode

IPTR child_irq_wait_thunk(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_exec_Wait_m(ctx, cpu);
}

IPTR child_irq_delay_thunk(struct M68KEmuContext *ctx, void *cpu)
{
    return thunk_dos_Delay_m(ctx, cpu);
}

IPTR child_irq_waitblit_thunk(struct M68KEmuContext *ctx, void *cpu)
{
    blit_wait_idle(ctx);
    return M68KEmu_GetD(cpu, 0);
}

/* The console fixture opens a request with no guest reply port or input handler. */
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr) { return NULL; }
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *ptr, UWORD type) { return 0; }
static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *io, UBYTE flags) { return FALSE; }
static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task) { assert(0); }
static void Disable(void) { assert(0); }
static void Enable(void) { assert(0); }
static void Remove(struct Node *node) { assert(0); }
static void ReplyMsg(struct Message *msg) { assert(0); }
void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot)
{ (void)ctx; (void)slot; }
static const struct M68KThunkEntry dev_std_tab[2], dev_console_tab[3], dev_timer_tab[7];

#include "no_console_window.h"
#include "devices.inc"
