/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    Host regression for native MsgPort twins when guest memory is freed and
    reused by another task. Exercises the production shadow table, heap
    allocator, m68k_port_twin(), m68k_port_twins_freed(), io_wait() and the
    reply port lookup in io_submit_map() that every submit path goes through.
*/
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef uint32_t ULONG;
typedef uintptr_t IPTR, BPTR;
typedef int32_t LONG;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef bool BOOL;

#define TRUE true
#define FALSE false

#define NT_MSGPORT  4
#define NT_MESSAGE  5
#define NT_FREEMSG  6
#define NT_REPLYMSG 7

#define PF_ACTION 3
#define PA_SIGNAL 0
#define PA_IGNORE 2

#define ADCMD_FREE 9
#define ADCMD_ALLOCATE 32

#define M68K_LIB_VERSION 20
#define M68K_LIB_REVISION 22
struct Device { struct { UWORD lib_Version, lib_Revision; } dd_Library; };
struct Unit { int unused; };

struct Task
{
    const char *name;
    BOOL alive;
    ULONG sigs;
    ULONG dead_signals;
};

struct __attribute__((__may_alias__)) Node
{
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE ln_Pri;
    char *ln_Name;
};

struct __attribute__((__may_alias__)) List
{
    struct Node *lh_Head;
    struct Node *lh_Tail;
    struct Node *lh_TailPred;
    UBYTE lh_Type;
    UBYTE l_pad;
};

struct MsgPort
{
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    struct Task *mp_SigTask;
    struct List mp_MsgList;
};

struct Message
{
    struct Node mn_Node;
    struct MsgPort *mn_ReplyPort;
    UWORD mn_Length;
};

struct IORequest
{
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
};

struct IOAudio
{
    struct IORequest ioa_Request;
    WORD ioa_AllocKey;
    UBYTE *ioa_Data;
    ULONG ioa_Length;
    UWORD ioa_Period, ioa_Volume, ioa_Cycles;
    struct Message ioa_WriteMsg;
};

#include "constants.inc"
#include "iomap.inc"
#include "runner.inc"

struct M68KHeapRegion
{
    ULONG start, end, free, avail, mh;
};

struct M68KEmuContext
{
    UBYTE *mem;
    struct { ULONG depth; } gil;
    ULONG mem_size;
    ULONG heap_start, heap_end;
    struct M68KHeapRegion rgn[2];
    BOOL low_guard, trace_calls, shadow_full_logged;
    BOOL faulted;
    struct M68KExecTask *detached;
    LONG forbid, disable;
    UWORD num_gobjs;
    char program_name[64];
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct MsgPort *retired_twins;
    UWORD num_port_twins;
    UWORD num_own_rps;      /* RastPort twins are not under test here */
    struct
    {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
        UBYTE streams_valid, exec_task;
        BPTR stream_native[3];
        ULONG stream_handle[3];
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
};

/* -- Host Exec double with dead-task and lifetime tracking -- */

#define MAX_ALLOCS 256
static struct
{
    void *ptr;
    BOOL freed;
} alloc_log[MAX_ALLOCS];
static unsigned alloc_count, uaf_errors, double_free_errors;

static struct Task *current_task;
static ULONG total_dead_signals;

/* Delayed completion hook used by io_wait() test. */
static struct IORequest *delayed_io;
static BOOL waiter_removed;
static unsigned delay_ticks_left, delay_calls, waitio_blocked_on_disarmed;
static unsigned delay_invocations;
static unsigned gil_releases, gil_obtains, io_aborts, io_collections, detach_tick;
static BOOL returned_pending;
static BOOL reply_on_bound_obtain, in_remover, block_native_abort;
static unsigned abort_ticks;
static struct M68KExecTask *poll_runner;

static void bug(const char *fmt, ...) { (void)fmt; }
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    (void)ctx;
    (void)fmt;
}
static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)ctx;
    (void)addr;
    (void)who;
    abort();
}
static void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}
static void m68k_heap_track_add(struct M68KEmuContext *ctx, ULONG blk, ULONG addr, ULONG size)
{
    (void)ctx;
    (void)blk;
    (void)addr;
    (void)size;
}
static void m68k_heap_track_del(struct M68KEmuContext *ctx, ULONG blk)
{
    (void)ctx;
    (void)blk;
}

static void NEWLIST(struct List *list)
{
    list->lh_Head = (struct Node *)&list->lh_Tail;
    list->lh_Tail = NULL;
    list->lh_TailPred = (struct Node *)&list->lh_Head;
}

static BOOL IsListEmpty(const struct List *list)
{
    return list->lh_TailPred == (const struct Node *)list;
}

static void AddTail(struct List *list, struct Node *node)
{
    node->ln_Pred = list->lh_TailPred;
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    if (IsListEmpty(list))
        list->lh_Head = node;
    else
        list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}

static void Remove(struct Node *node)
{
    struct Node *succ = node->ln_Succ;
    struct Node *pred = node->ln_Pred;

    memcpy((UBYTE *)succ + offsetof(struct Node, ln_Pred), &pred, sizeof(pred));
    memcpy((UBYTE *)pred + offsetof(struct Node, ln_Succ), &succ, sizeof(succ));
    node->ln_Succ = NULL;
    node->ln_Pred = NULL;
}

static struct Message *GetMsg(struct MsgPort *port)
{
    struct Node *node;

    if (IsListEmpty(&port->mp_MsgList))
        return NULL;
    node = port->mp_MsgList.lh_Head;
    Remove(node);
    return (struct Message *)node;
}

static APTR AllocVec(size_t size, ULONG flags)
{
    void *p = (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size);

    if (!p)
        return NULL;
    if (alloc_count >= MAX_ALLOCS)
        abort();
    alloc_log[alloc_count].ptr = p;
    alloc_log[alloc_count].freed = FALSE;
    alloc_count++;
    return p;
}

static void FreeVec(APTR p)
{
    unsigned i;

    if (!p)
        return;
    for (i = 0; i < alloc_count; i++)
    {
        if (alloc_log[i].ptr == p)
        {
            if (alloc_log[i].freed)
                double_free_errors++;
            alloc_log[i].freed = TRUE;
            free(p);
            return;
        }
    }
    abort();
}

static BOOL alloc_is_live(const void *p)
{
    unsigned i;

    for (i = 0; i < alloc_count; i++)
        if (alloc_log[i].ptr == p)
            return !alloc_log[i].freed;
    return FALSE;
}

static unsigned count_live_allocs(void)
{
    unsigned i, n = 0;

    for (i = 0; i < alloc_count; i++)
        if (!alloc_log[i].freed)
            n++;
    return n;
}

static void cleanup_all_allocs(void)
{
    unsigned i;

    for (i = 0; i < alloc_count; i++)
    {
        if (!alloc_log[i].freed)
        {
            free(alloc_log[i].ptr);
            alloc_log[i].freed = TRUE;
        }
    }
    alloc_count = 0;
}

static struct Task *FindTask(const void *name)
{
    (void)name;
    return current_task;
}

static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *port = (struct MsgPort *)AllocVec(sizeof(*port), MEMF_PUBLIC | MEMF_CLEAR);

    if (!port)
        return NULL;
    port->mp_Node.ln_Type = NT_MSGPORT;
    port->mp_Flags = PA_SIGNAL;
    port->mp_SigBit = 16;
    port->mp_SigTask = current_task;
    NEWLIST(&port->mp_MsgList);
    return port;
}

static void Signal(struct Task *task, ULONG mask)
{
    if (!task)
        return;
    if (!task->alive)
    {
        task->dead_signals++;
        total_dead_signals++;
    }
    task->sigs |= mask;
}

static void ReplyMsg(struct Message *msg)
{
    struct MsgPort *rp = msg->mn_ReplyPort;

    if (!rp)
    {
        msg->mn_Node.ln_Type = NT_FREEMSG;
        return;
    }
    if (!alloc_is_live(rp))
    {
        uaf_errors++;
        return;
    }
    msg->mn_Node.ln_Type = NT_REPLYMSG;
    AddTail(&rp->mp_MsgList, &msg->mn_Node);
    if ((rp->mp_Flags & PF_ACTION) == PA_SIGNAL && rp->mp_SigTask)
        Signal(rp->mp_SigTask, 1UL << (rp->mp_SigBit & 31));
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    return io->io_Message.mn_Node.ln_Type == NT_MESSAGE ? NULL : io;
}
static ULONG Wait(ULONG mask) { (void)mask; abort(); }

/* io_submit_map() can wait for another task's mark on an audio copy */
static void m68k_gil_release(struct M68KEmuContext *ctx)
{
    (void)ctx;
    gil_releases++;
    if (poll_runner && !in_remover)
        poll_runner->removal_safe = FALSE;
}

static void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    (void)ctx;
    gil_obtains++;
    if (poll_runner && !in_remover)
        poll_runner->removal_safe = TRUE;
    if (reply_on_bound_obtain && delay_calls == EXEC_REMOVE_WAIT_TICKS + 1)
    {
        reply_on_bound_obtain = FALSE;
        ReplyMsg(&delayed_io->io_Message);
    }
}

static void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    m68k_gil_release(ctx);
    if (poll_runner && !in_remover)
        poll_runner->removal_safe = TRUE;
}

static struct M68KExecTask *exec_task_record(struct M68KEmuContext *ctx, struct Task *task)
{
    if (!poll_runner || poll_runner->ctx != ctx || task != current_task)
        abort();
    return poll_runner;
}

static BOOL m68k_wait_timer(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    (void)ctx;
    (void)m;
    return FALSE;  /* No running CPU in this fixture. */
}

static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return !in_remover && waiter_removed;
}

static BOOL exec_task_waiting_for_gil(struct M68KEmuContext *ctx, struct Task *task)
{
    (void)ctx;
    (void)task;
    return FALSE;  /* the runner is still inside the native call */
}

static BOOL m68k_eng_wait_idle(struct M68KEmuContext *ctx)
{
    (void)ctx;
    abort();  /* the remover has no saved nesting or active engine */
}

static void m68k_nest_counts(struct M68KEmuContext *ctx) { (void)ctx; }
static void Delay(ULONG ticks);
#include "removal.inc"

/* Resume the remover while the poller still owns the native request. */
static void resume_remover(void)
{
    struct M68KEmuContext *ctx = poll_runner->ctx;

    in_remover = TRUE;
    exec_task_wait_removal(ctx, poll_runner, current_task);
    in_remover = FALSE;
    returned_pending = !ctx->faulted && ctx->detached == poll_runner &&
        !ctx->num_shadows && !poll_runner->task && !poll_runner->done && !poll_runner->removers &&
        ctx->ioreqs[0].waiting && ctx->ioreqs[0].pending && ctx->ioreqs[0].queued &&
        !CheckIO(delayed_io) && !io_collections;
    detach_tick = delay_calls;
}

static void AbortIO(struct IORequest *io)
{
    if (!CheckIO(io))
    {
        io_aborts++;
        io->io_Error = IOERR_ABORTED;
        if (block_native_abort)
        {
            resume_remover();
            ReplyMsg(&io->io_Message);
        }
    }
}

static void Delay(ULONG ticks)
{
    if (++delay_invocations > 4u * EXEC_REMOVE_WAIT_TICKS)
    {
        fputs("FAIL: port-twin fixture exceeded its Delay budget\n", stderr);
        abort();
    }
    if (in_remover)
    {
        abort_ticks += ticks;
        return;
    }
    if (poll_runner && poll_runner->ctx->detached && !detach_tick)
        resume_remover();
    delay_calls++;
    if (poll_runner)
        poll_runner->stopped = waiter_removed = TRUE;
    if (delayed_io && delay_ticks_left > 0)
    {
        delay_ticks_left--;
        if (delay_ticks_left == 0)
            ReplyMsg(&delayed_io->io_Message);
    }
}

static BYTE WaitIO(struct IORequest *io)
{
    struct MsgPort *rp = io->io_Message.mn_ReplyPort;

    if (io->io_Message.mn_Node.ln_Type == NT_MESSAGE)
    {
        if (!rp || (rp->mp_Flags & PF_ACTION) == PA_IGNORE || rp->mp_SigTask != current_task)
        {
            waitio_blocked_on_disarmed++;
            return -1;
        }
        return io->io_Error;
    }
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG && io->io_Message.mn_Node.ln_Succ)
    {
        Remove(&io->io_Message.mn_Node);
        io_collections++;
    }
    return io->io_Error;
}

/* io_submit_map() reaches these only for audio requests. */
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *c, const char *name)
{
    (void)c;
    (void)name;
    abort();
}
static struct M68KIoMap *audio_open_owner(struct M68KEmuContext *c, UWORD key,
                                          struct M68KIoMap *owner)
{
    (void)c;
    (void)key;
    (void)owner;
    abort();
}
static BOOL audio_copy_idle(struct M68KEmuContext *c, struct M68KIoMap *m)
{
    (void)c;
    (void)m;
    abort();
}
static BOOL audio_copy_reply_port(struct M68KEmuContext *c, struct M68KIoMap *m)
{
    (void)c;
    (void)m;
    abort();
}
static struct M68KIoMap *io_free_slot(struct M68KEmuContext *c)
{
    (void)c;
    abort();
}
static void io_slot_done(struct M68KEmuContext *c, struct M68KIoMap *m)
{
    (void)c;
    (void)m;
}
/* Every request this fixture submits is open, so none is a new copy. */
static struct M68KIoMap *io_new_copy(struct M68KEmuContext *c, ULONG addr, const struct M68KIoMap *replace)
{
    (void)c;
    (void)addr;
    abort();
}

static inline void m68k_own_rps_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}

static void Disable(void) {}
static void Enable(void) {}

#include "accessors.inc"
static const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return &waiter_removed;
}

static ULONG M68KEmu_GetA(void *cpu, unsigned reg)
{
    if (reg != 1)
        abort();
    return *(const ULONG *)cpu;
}

static BOOL input_handler_command(const struct M68KIoMap *m)
{
    if (m->kind == DEV_INPUT)
        abort();
    return FALSE;
}

static void m68k_ioreq_out(struct M68KEmuContext *ctx, APTR native)
{
    const struct IORequest *io = native;

    ctx->mem[ctx->ioreqs[0].m68k + IO_ERROR] = (UBYTE)io->io_Error;
    ctx->mem[ctx->ioreqs[0].m68k + IO_FLAGS] = io->io_Flags;
}

static BOOL m68k_release_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    abort();                            /* no copies here */
}

static BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{ (void)ctx; (void)port; return FALSE; }

#include "production.inc"

/* -- Fixture helpers -- */

#define CHIP_START 0x1000u
#define CHIP_BYTES 0x4000u
#define FAST_BYTES 0x10000u

static UBYTE arena[M68KEMU_CHIP_END + FAST_BYTES];
static struct M68KEmuContext ctx;
static unsigned checks, failures;

#define CHECK(cond, label) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (label)); \
    } \
} while (0)

static void init_region(int idx, ULONG start, ULONG bytes)
{
    ctx.rgn[idx].start = start;
    ctx.rgn[idx].end = start + bytes;
    ctx.rgn[idx].free = start;
    ctx.rgn[idx].avail = bytes;
    ctx.rgn[idx].mh = 0;
    m68k_write32(&ctx, start + FB_NEXT, 0);
    m68k_write32(&ctx, start + FB_SIZE, bytes);
}

static void reset_fixture(void)
{
    cleanup_all_allocs();
    memset(arena, 0, sizeof(arena));
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = arena;
    ctx.mem_size = sizeof(arena);
    ctx.heap_start = CHIP_START;
    ctx.heap_end = sizeof(arena);
    init_region(RGN_CHIP, CHIP_START, CHIP_BYTES);
    init_region(RGN_FAST, M68KEMU_CHIP_END, FAST_BYTES);
    uaf_errors = 0;
    double_free_errors = 0;
    total_dead_signals = 0;
    delayed_io = NULL;
    delay_ticks_left = 0;
    delay_calls = 0;
    delay_invocations = 0;
    waitio_blocked_on_disarmed = 0;
    waiter_removed = FALSE;
    gil_releases = gil_obtains = io_aborts = io_collections = detach_tick = 0;
    returned_pending = FALSE;
    reply_on_bound_obtain = in_remover = block_native_abort = FALSE;
    abort_ticks = 0;
    poll_runner = NULL;
}

static void init_guest_port(ULONG addr, UBYTE sigbit)
{
    memset(ctx.mem + addr, 0, 34);
    ctx.mem[addr + 8] = NT_MSGPORT;
    ctx.mem[addr + 14] = PA_SIGNAL;
    ctx.mem[addr + 15] = sigbit;
}

/* -- Test 1: Same guest port address reused by a second task (CreatePort/DeletePort) -- */
static void test_reused_port_wakes_second_task(void)
{
    struct Task task1 = { "task1", TRUE, 0, 0 };
    struct Task task2 = { "task2", TRUE, 0, 0 };
    struct Message msg1, msg2;
    struct MsgPort *twin1, *twin2;
    ULONG mport1, mport2;
    BOOL own = FALSE;

    reset_fixture();

    /* Task 1 allocates a guest MsgPort, uses it for device I/O, frees it, and exits. */
    current_task = &task1;
    mport1 = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    CHECK(mport1 != 0, "task1 allocated guest MsgPort");
    init_guest_port(mport1, 19);

    twin1 = m68k_port_twin(&ctx, mport1, &own);
    CHECK(twin1 != NULL && !own, "task1 created native port twin");
    if (!twin1)
        return;
    CHECK(twin1->mp_SigTask == &task1 && twin1->mp_SigBit == 19,
          "twin1 targets task1 and its signal bit");

    memset(&msg1, 0, sizeof(msg1));
    msg1.mn_ReplyPort = twin1;
    ReplyMsg(&msg1);
    CHECK(task1.sigs == (1UL << 19), "reply on twin1 wakes task1 while alive");
    CHECK(GetMsg(twin1) == &msg1, "task1 dequeued its reply");

    M68KEmu_HeapFree(&ctx, mport1, 34);
    task1.alive = FALSE;

    /* Task 2 allocates a guest MsgPort at the exact same address with a new signal bit. */
    current_task = &task2;
    mport2 = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    CHECK(mport2 == mport1, "task2 reused the freed guest port address");
    init_guest_port(mport2, 23);

    twin2 = m68k_port_twin(&ctx, mport2, &own);
    CHECK(twin2 != NULL && !own, "task2 obtained native port twin");
    if (!twin2)
        return;
    CHECK(twin2 != twin1, "task2 received a fresh native twin, not task1's stale twin");
    CHECK(twin2->mp_SigTask == &task2 && twin2->mp_SigBit == 23 && twin2->mp_Flags == PA_SIGNAL,
          "twin2 targets task2 and signal bit 23");

    memset(&msg2, 0, sizeof(msg2));
    msg2.mn_ReplyPort = twin2;
    ReplyMsg(&msg2);
    CHECK(task2.sigs == (1UL << 23), "device reply wakes task2");
    CHECK(task1.dead_signals == 0 && total_dead_signals == 0,
          "dead task1 receives zero signals");
    CHECK(GetMsg(twin2) == &msg2, "task2 dequeues its reply from twin2");
    CHECK(ctx.num_shadows == 1, "stale twin was dropped from shadow_map");
    CHECK(uaf_errors == 0 && double_free_errors == 0, "no host memory errors");
}

/* -- Test 2: Multiple MsgPorts embedded inside a freed task stack block -- */
static void test_stack_embedded_ports_reused(void)
{
    struct Task task1 = { "worker1", TRUE, 0, 0 };
    struct Task task2 = { "worker2", TRUE, 0, 0 };
    struct Message msgA, msgB;
    struct MsgPort *twinA1, *twinB1, *twinA2, *twinB2;
    ULONG stk1, stk2, pA, pB;
    BOOL own = FALSE;

    reset_fixture();

    current_task = &task1;
    stk1 = M68KEmu_HeapAlloc(&ctx, 4096, MEMF_FAST | MEMF_CLEAR);
    CHECK(stk1 != 0, "worker1 allocated stack block");
    pA = stk1 + 256;
    pB = stk1 + 512;
    init_guest_port(pA, 17);
    init_guest_port(pB, 18);

    twinA1 = m68k_port_twin(&ctx, pA, &own);
    twinB1 = m68k_port_twin(&ctx, pB, &own);
    CHECK(twinA1 && twinB1 && twinA1 != twinB1, "worker1 created two stack-embedded twins");
    if (!twinA1 || !twinB1)
        return;

    M68KEmu_HeapFree(&ctx, stk1, 4096);
    task1.alive = FALSE;

    CHECK(shadow_lookup(&ctx, pA) == NULL && shadow_lookup(&ctx, pB) == NULL,
          "both stack-embedded port twins forgotten when stack block is freed");
    CHECK(twinA1->mp_Flags == PA_IGNORE && twinA1->mp_SigTask == NULL,
          "disarmed first stack twin on free");
    CHECK(twinB1->mp_Flags == PA_IGNORE && twinB1->mp_SigTask == NULL,
          "disarmed second stack twin on free");

    current_task = &task2;
    stk2 = M68KEmu_HeapAlloc(&ctx, 4096, MEMF_FAST | MEMF_CLEAR);
    CHECK(stk2 == stk1, "worker2 reused the freed stack block");
    init_guest_port(pA, 25);
    init_guest_port(pB, 26);

    twinA2 = m68k_port_twin(&ctx, pA, &own);
    twinB2 = m68k_port_twin(&ctx, pB, &own);
    CHECK(twinA2 && twinB2 && twinA2 != twinA1 && twinB2 != twinB1,
          "worker2 gets fresh twins for both stack ports");

    memset(&msgA, 0, sizeof(msgA));
    memset(&msgB, 0, sizeof(msgB));
    msgA.mn_ReplyPort = twinA2;
    msgB.mn_ReplyPort = twinB2;
    ReplyMsg(&msgA);
    ReplyMsg(&msgB);
    CHECK(task2.sigs == ((1UL << 25) | (1UL << 26)), "worker2 woken for both stack ports");
    CHECK(task1.dead_signals == 0 && total_dead_signals == 0,
          "dead worker1 receives zero signals");
    CHECK(ctx.num_shadows == 2, "shadow_map holds only worker2's two twins");
}

/* -- Test 3: In-flight request replying after guest port is freed -- */
static void test_inflight_reply_and_iowait_on_disarmed_twin(void)
{
    struct Task task1 = { "inflight1", TRUE, 0, 0 };
    struct Task task2 = { "inflight2", TRUE, 0, 0 };
    struct IORequest io1, io2;
    struct M68KIoMap map2;
    BOOL mine;
    struct MsgPort *twin1, *twin2;
    ULONG mport1, mport2;
    BOOL own = FALSE;

    reset_fixture();

    current_task = &task1;
    mport1 = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    init_guest_port(mport1, 20);
    twin1 = m68k_port_twin(&ctx, mport1, &own);
    CHECK(twin1 != NULL, "inflight1 created twin1");
    if (!twin1)
        return;

    memset(&io1, 0, sizeof(io1));
    io1.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io1.io_Message.mn_ReplyPort = twin1;

    /* Guest frees its port block and exits while io1 is still in flight. */
    M68KEmu_HeapFree(&ctx, mport1, 34);
    task1.alive = FALSE;

    CHECK(alloc_is_live(twin1), "in-flight twin1 stays allocated (no UAF)");
    CHECK(twin1->mp_Flags == PA_IGNORE && twin1->mp_SigTask == NULL,
          "in-flight twin1 is disarmed to PA_IGNORE with NULL SigTask");
    CHECK(shadow_lookup(&ctx, mport1) == NULL,
          "in-flight twin1 removed from shadow_map");

    /* Task 2 reuses the same guest port address before io1 completes. */
    current_task = &task2;
    mport2 = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    CHECK(mport2 == mport1, "inflight2 reused guest port address");
    init_guest_port(mport2, 24);
    twin2 = m68k_port_twin(&ctx, mport2, &own);
    CHECK(twin2 != NULL && twin2 != twin1, "inflight2 received a separate native twin");

    /* Late device reply lands on twin1: safe, no UAF, signals nobody. */
    ReplyMsg(&io1.io_Message);
    CHECK(uaf_errors == 0, "late reply on disarmed twin1 hits valid memory");
    CHECK(!IsListEmpty(&twin1->mp_MsgList), "late reply queued onto twin1");
    CHECK(task1.dead_signals == 0 && total_dead_signals == 0,
          "late reply on disarmed twin1 does not signal dead task1");
    CHECK(task2.sigs == 0, "late reply on twin1 does not spuriously wake task2");

    /* Wait path: io_wait() on a request whose reply port was disarmed must poll
       CheckIO()+Delay(1) instead of blocking forever on a PA_IGNORE port. */
    memset(&io2, 0, sizeof(io2));
    io2.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io2.io_Message.mn_ReplyPort = twin1;
    io2.io_Error = 0;
    memset(&map2, 0, sizeof(map2));
    map2.native = &io2;
    delayed_io = &io2;
    delay_ticks_left = 2;

    CHECK(io_wait(&ctx, &map2, map2.m68k, &mine) == 0, "io_wait completes on a disarmed port twin");
    CHECK(delay_calls == 2, "io_wait polled Delay(1) until the reply arrived");
    CHECK(waitio_blocked_on_disarmed == 0, "WaitIO never blocked on a PA_IGNORE port");
    CHECK(task1.dead_signals == 0 && task2.sigs == 0,
          "delayed reply on disarmed twin1 still signalled nobody");

    /* Only the action bits of mp_Flags say PA_IGNORE: a port of this task
       with another flag bit set still never signals, so io_wait() polls. */
    if (!twin2)
        return;
    twin2->mp_Flags = PA_IGNORE | 0x80;
    memset(&io2, 0, sizeof(io2));
    io2.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io2.io_Message.mn_ReplyPort = twin2;
    delayed_io = &io2;
    delay_ticks_left = 2;
    delay_calls = 0;
    gil_releases = gil_obtains = 0;
    CHECK(io_wait(&ctx, &map2, map2.m68k, &mine) == 0 && delay_calls == 2 && waitio_blocked_on_disarmed == 0,
          "io_wait polls a PA_IGNORE port whose other flag bits are set");
    CHECK(gil_releases == 1 && gil_obtains == 1,
          "a live poll releases the program lock once through reply collection");
}

enum PollReply { REPLY_SOON, REPLY_AT_BOUND, REPLY_LATE, BLOCK_ABORT };

static void test_stopped_poll_thunk(enum PollReply reply)
{
    struct Task task = { "poller", TRUE, 0, 0 };

    reset_fixture();
    current_task = &task;
    struct MsgPort *port = CreateMsgPort();
    if (!port)
        abort();
    io_port_task(port, NULL);
    struct IORequest io = {
        .io_Message = { .mn_Node = { .ln_Type = NT_MESSAGE }, .mn_ReplyPort = port },
    };
    ULONG addr = M68KEmu_HeapAlloc(&ctx, IO_LENGTH + 4, MEMF_CLEAR);
    ULONG task_addr = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    struct M68KExecTask run = { .ctx = &ctx, .task = task_addr, .entered = TRUE };
    shadow_register(&ctx, task_addr, &task, 0);
    ctx.shadow_map[0].exec_task = TRUE;
    ctx.ioreqs[0] = (struct M68KIoMap){
        .m68k = addr, .native = &io, .pending = TRUE, .queued = TRUE, .kind = DEV_TIMER,
    };
    ctx.mem[addr + IO_ERROR] = 0x5A;
    ctx.mem[addr + IO_FLAGS] = 0xA5;
    delayed_io = &io;
    poll_runner = &run;
    block_native_abort = reply == BLOCK_ABORT;
    reply_on_bound_obtain = reply == REPLY_AT_BOUND;
    if (reply == REPLY_SOON)
        delay_ticks_left = 3;
    if (reply == REPLY_LATE)
        delay_ticks_left = EXEC_REMOVE_WAIT_TICKS + 2;

    const IPTR err = m68k_WaitIO(&ctx, &addr);
    CHECK(err == (IPTR)(LONG)IOERR_ABORTED && io_aborts == 1 && io_collections == 1 &&
          IsListEmpty(&port->mp_MsgList) && !ctx.ioreqs[0].pending &&
          io.io_Message.mn_Node.ln_Type == NT_REPLYMSG &&
          ctx.mem[addr + IO_ERROR] == 0x5A && ctx.mem[addr + IO_FLAGS] == 0xA5 &&
          !ctx.faulted && !ctx.ioreqs[0].waiting && !ctx.ioreqs[0].queued,
          "a stopped poller aborts unit-zero timer I/O and collects once without copy-out");
    if (reply == BLOCK_ABORT)
        CHECK(returned_pending && abort_ticks == EXEC_REMOVE_WAIT_TICKS && delay_calls == 1,
              "the remover returns while the stopped poller's native abort is blocked");
    else if (reply == REPLY_LATE)
        CHECK(returned_pending && detach_tick == EXEC_REMOVE_WAIT_TICKS + 1 &&
              delay_calls > detach_tick && !abort_ticks,
              "the remover returns at the poll bound before the late reply is collected");
    else
        CHECK(!ctx.detached && shadow_lookup(&ctx, task_addr) == &task &&
              delay_calls == ((reply == REPLY_SOON) ? 3 : EXEC_REMOVE_WAIT_TICKS + 1),
              "a reply within the bound or at the locked sample avoids detachment");
    poll_runner = ctx.detached = NULL;
    FreeVec(port);
}

/* -- Test 4: Adjacent blocks, bogus frees and non-twin shadows stay untouched -- */
static void test_scope_and_non_twin_shadows_untouched(void)
{
    struct Task task1 = { "scope", TRUE, 0, 0 };
    struct MsgPort *t0, *t1, *t2;
    struct MsgPort fake_userport, fake_created_port;
    ULONG b0, b1, b2;
    BOOL own = FALSE;

    reset_fixture();
    current_task = &task1;

    b0 = M68KEmu_HeapAlloc(&ctx, 128, MEMF_FAST | MEMF_CLEAR);
    b1 = M68KEmu_HeapAlloc(&ctx, 128, MEMF_FAST | MEMF_CLEAR);
    b2 = M68KEmu_HeapAlloc(&ctx, 128, MEMF_FAST | MEMF_CLEAR);
    CHECK(b0 && b1 && b2, "allocated three distinct blocks");

    init_guest_port(b0, 16);
    init_guest_port(b1, 17);
    init_guest_port(b2, 18);
    t0 = m68k_port_twin(&ctx, b0, &own);
    t1 = m68k_port_twin(&ctx, b1, &own);
    t2 = m68k_port_twin(&ctx, b2, &own);
    CHECK(t0 && t1 && t2, "created three port twins");
    if (!t0 || !t1 || !t2)
        return;

    /* Non-twin shadows inside b1 (Window->UserPort type 4, layout MsgPort type 193). */
    memset(&fake_userport, 0, sizeof(fake_userport));
    fake_userport.mp_Flags = PA_SIGNAL;
    fake_userport.mp_SigTask = &task1;
    memset(&fake_created_port, 0, sizeof(fake_created_port));
    fake_created_port.mp_Flags = PA_SIGNAL;
    fake_created_port.mp_SigTask = &task1;
    CHECK(shadow_register(&ctx, b1 + 40, &fake_userport, 4) == b1 + 40,
          "registered type-4 UserPort shadow inside b1");
    CHECK(shadow_register(&ctx, b1 + 80, &fake_created_port, 193) == b1 + 80,
          "registered layout MsgPort shadow inside b1");

    /* Invalid frees must not disturb live twins. */
    M68KEmu_HeapFree(&ctx, 0, 128);
    M68KEmu_HeapFree(&ctx, 0x100, 128);
    CHECK(shadow_lookup(&ctx, b1) == t1 && t1->mp_SigTask == &task1,
          "ignored frees leave live twin untouched");

    /* Freeing b1 forgets and disarms only b1's twin. */
    M68KEmu_HeapFree(&ctx, b1, 128);
    CHECK(shadow_lookup(&ctx, b1) == NULL && t1->mp_Flags == PA_IGNORE && t1->mp_SigTask == NULL,
          "b1 twin forgotten and disarmed");
    CHECK(shadow_lookup(&ctx, b0) == t0 && t0->mp_Flags == PA_SIGNAL && t0->mp_SigTask == &task1,
          "neighbor block b0 twin untouched");
    CHECK(shadow_lookup(&ctx, b2) == t2 && t2->mp_Flags == PA_SIGNAL && t2->mp_SigTask == &task1,
          "neighbor block b2 twin untouched");
    CHECK(shadow_lookup(&ctx, b1 + 40) == &fake_userport &&
          fake_userport.mp_Flags == PA_SIGNAL && fake_userport.mp_SigTask == &task1,
          "type-4 UserPort shadow untouched");
    CHECK(shadow_lookup(&ctx, b1 + 80) == &fake_created_port &&
          fake_created_port.mp_Flags == PA_SIGNAL && fake_created_port.mp_SigTask == &task1,
          "layout MsgPort shadow untouched");

    /* Double free of b1 is ignored and leaves remaining shadows intact. */
    M68KEmu_HeapFree(&ctx, b1, 128);
    CHECK(shadow_lookup(&ctx, b0) == t0 && shadow_lookup(&ctx, b2) == t2,
          "double free leaves other twins intact");
}

/* -- Test 5: io_wait() called by a task other than the armed reply port's task -- */
static void test_iowait_other_task_on_armed_port(void)
{
    struct Task owner = { "owner", TRUE, 0, 0 };
    struct Task waiter = { "waiter", TRUE, 0, 0 };
    struct IORequest io;
    struct M68KIoMap map;
    BOOL mine;
    struct MsgPort *twin;
    ULONG mport;
    BOOL own = FALSE;

    reset_fixture();

    current_task = &owner;
    mport = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    init_guest_port(mport, 21);
    twin = m68k_port_twin(&ctx, mport, &own);
    CHECK(twin != NULL && twin->mp_Flags == PA_SIGNAL && twin->mp_SigTask == &owner,
          "owner created armed twin");
    if (!twin)
        return;

    memset(&io, 0, sizeof(io));
    io.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io.io_Message.mn_ReplyPort = twin;
    io.io_Error = 0;
    memset(&map, 0, sizeof(map));
    map.native = &io;

    /* A different task waits on the request: must poll CheckIO()+Delay(1)
       instead of calling WaitIO() on owner's port. */
    current_task = &waiter;
    delayed_io = &io;
    delay_ticks_left = 2;

    CHECK(io_wait(&ctx, &map, map.m68k, &mine) == 0, "io_wait from another task completes cleanly");
    CHECK(delay_calls == 2, "io_wait polled Delay(1) while waiting on another task's port");
    CHECK(waitio_blocked_on_disarmed == 0, "WaitIO never blocked on another task's port");
    CHECK(owner.sigs == (1UL << 21), "reply on armed port still signalled its owning task");
    CHECK(waiter.sigs == 0, "waiting task was not spuriously signalled");
}

/* -- Test 6: Retired twins freed at context teardown; open IORequest and pinned kept -- */
static void test_retired_twins_context_cleanup(void)
{
    struct Task task1 = { "loop1", TRUE, 0, 0 };
    struct IORequest open_io;
    struct Message late_open, late_pinned;
    struct MsgPort *t_free, *t_open, *t_pinned;
    ULONG p_free, p_open, p_pinned;
    unsigned i;
    BOOL own = FALSE;

    reset_fixture();
    current_task = &task1;

    /* 64 create/use/free iterations retire 64 twins, all freed on context cleanup. */
    for (i = 0; i < 64; i++)
    {
        ULONG mp = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
        struct MsgPort *tw;

        init_guest_port(mp, (UBYTE)(16 + (i & 7)));
        tw = m68k_port_twin(&ctx, mp, &own);
        CHECK(tw != NULL, "loop created port twin");
        M68KEmu_HeapFree(&ctx, mp, 34);
    }
    CHECK(count_live_allocs() == 64, "all 64 retired twins stay live during the run");
    m68k_port_twins_cleanup(&ctx);
    CHECK(count_live_allocs() == 0, "context cleanup frees all 64 unpinned retired twins");
    CHECK(ctx.retired_twins == NULL && double_free_errors == 0,
          "retired twin list emptied cleanly with zero double frees");

    /* Mix of unpinned closed, unpinned open non-audio IORequest, and pinned twin. */
    reset_fixture();
    current_task = &task1;

    p_free = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    p_open = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    p_pinned = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    init_guest_port(p_free, 16);
    init_guest_port(p_open, 17);
    init_guest_port(p_pinned, 18);

    t_free = m68k_port_twin(&ctx, p_free, &own);
    t_open = m68k_port_twin(&ctx, p_open, &own);
    t_pinned = m68k_port_twin(&ctx, p_pinned, &own);
    CHECK(t_free && t_open && t_pinned, "created three twins for cleanup discrimination");

    /* Simulate an unclosed non-audio IORequest still naming t_open. */
    memset(&open_io, 0, sizeof(open_io));
    open_io.io_Message.mn_ReplyPort = t_open;
    ctx.ioreqs[0].m68k = 0x1234;
    ctx.ioreqs[0].native = &open_io;
    ctx.ioreqs[0].kind = DEV_TIMER;

    /* Simulate an external native holder (Window->UserPort / CxObj / SendPkt) pinning t_pinned. */
    m68k_port_twin_pin(&ctx, t_pinned);

    M68KEmu_HeapFree(&ctx, p_free, 34);
    M68KEmu_HeapFree(&ctx, p_open, 34);
    M68KEmu_HeapFree(&ctx, p_pinned, 34);
    task1.alive = FALSE;

    m68k_port_twins_cleanup(&ctx);
    CHECK(!alloc_is_live(t_free), "unpinned closed retired twin freed at context teardown");
    CHECK(alloc_is_live(t_open), "retired twin still named by open IORequest kept allocated");
    CHECK(alloc_is_live(t_pinned), "pinned retired twin kept allocated past teardown");

    /* Late replies to both retained twins after teardown stay safe and silent. */
    memset(&late_open, 0, sizeof(late_open));
    late_open.mn_ReplyPort = t_open;
    memset(&late_pinned, 0, sizeof(late_pinned));
    late_pinned.mn_ReplyPort = t_pinned;
    ReplyMsg(&late_open);
    ReplyMsg(&late_pinned);
    CHECK(uaf_errors == 0 && task1.dead_signals == 0 && total_dead_signals == 0,
          "late replies to retained open-IORequest and pinned twins cause no UAF or dead signal");
}

/* -- Device requests: the reply port is looked up again when a request is submitted -- */

#define IOREQ_BYTES 48

static ULONG guest_ioreq(ULONG replyport)
{
    ULONG a = M68KEmu_HeapAlloc(&ctx, IOREQ_BYTES, MEMF_FAST | MEMF_CLEAR);

    if (a)
        m68k_write32(&ctx, a + IO_REPLYPORT, replyport);
    return a;
}

/* What m68k_OpenDevice() leaves for a request whose reply port is in guest memory. */
static struct M68KIoMap *open_request(ULONG mio, struct IORequest *io, UBYTE kind)
{
    struct M68KIoMap *m = &ctx.ioreqs[0];
    BOOL own = TRUE;

    memset(io, 0, sizeof(*io));
    io->io_Message.mn_ReplyPort = m68k_port_twin(&ctx, m68k_read32(&ctx, mio + IO_REPLYPORT), &own);
    io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    memset(m, 0, sizeof(*m));
    m->m68k = mio;
    m->native = io;
    m->kind = kind;
    return io->io_Message.mn_ReplyPort && !own ? m : NULL;
}

/* SendIO(): the submit path maps the request, then the device holds it. */
static struct M68KIoMap *submit(ULONG mio)
{
    struct M68KIoMap *m = io_submit_map(&ctx, mio);

    if (m)
    {
        m->pending = TRUE;
        m->native->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    }
    return m;
}

/* GetMsg() on the reply port and the copy out, which clears pending. */
static BOOL collect(struct M68KIoMap *m)
{
    BOOL got = GetMsg(m->native->io_Message.mn_ReplyPort) == &m->native->io_Message;

    m->pending = FALSE;
    return got;
}

/* -- Test 7: CreatePort/SendIO/WaitPort/GetMsg/DeletePort in a loop, port back at the same address -- */
static void test_reply_port_reresolved_same_address(void)
{
    struct Task task = { "looper", TRUE, 0, 0 };
    struct IORequest io;
    struct M68KIoMap *m;
    struct MsgPort *twin1, *twin2;
    ULONG port1, port2, mio;

    reset_fixture();
    current_task = &task;

    /* The request first, so the port's block is the one the heap reuses. */
    mio = guest_ioreq(0);
    CHECK(mio != 0, "allocated the guest timer request");
    if (!mio)
        return;
    port1 = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    CHECK(port1 != 0, "allocated the first guest reply port");
    if (!port1)
        return;
    init_guest_port(port1, 20);
    m68k_write32(&ctx, mio + IO_REPLYPORT, port1);
    m = open_request(mio, &io, DEV_TIMER);
    CHECK(m != NULL, "OpenDevice gave the request the twin of its guest port");
    if (!m)
        return;
    twin1 = io.io_Message.mn_ReplyPort;

    CHECK(submit(mio) == m && io.io_Message.mn_ReplyPort == twin1,
          "first SendIO keeps the twin of the port OpenDevice saw");
    ReplyMsg(&io.io_Message);
    CHECK(task.sigs == (1UL << 20) && collect(m), "first reply reaches the task's port");
    task.sigs = 0;

    /* DeletePort() then CreatePort(): the heap hands back the same address. */
    M68KEmu_HeapFree(&ctx, port1, 34);
    CHECK(twin1->mp_Flags == PA_IGNORE && twin1->mp_SigTask == NULL,
          "freeing the guest port disarms its twin");
    port2 = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    CHECK(port2 == port1, "the new guest port is at the same address");
    init_guest_port(port2, 20);
    m68k_write32(&ctx, mio + IO_REPLYPORT, port2);

    CHECK(submit(mio) == m, "second SendIO maps the same request");
    twin2 = io.io_Message.mn_ReplyPort;
    CHECK(twin2 != NULL, "the native request has a reply port");
    if (!twin2)
        return;
    CHECK(twin2 != twin1 && twin2 == shadow_lookup(&ctx, port2),
          "the native request names the new port's twin, not the disarmed one");
    CHECK(twin2->mp_Flags == PA_SIGNAL && twin2->mp_SigTask == &task && twin2->mp_SigBit == 20,
          "the new twin signals the task on the new port's bit");
    ReplyMsg(&io.io_Message);
    CHECK(task.sigs == (1UL << 20), "the reply wakes WaitPort() on the new port");
    CHECK(collect(m) && IsListEmpty(&twin1->mp_MsgList),
          "GetMsg() on the new port finds the reply; nothing went to the old twin");
    CHECK(ctx.num_port_twins == 1, "one live port twin is counted");
    CHECK(uaf_errors == 0 && total_dead_signals == 0, "no host memory errors or dead signals");
}

/* -- Test 8: the program sets a port at another address between requests -- */
static void test_reply_port_reresolved_other_address(void)
{
    struct Task task = { "switcher", TRUE, 0, 0 };
    struct IORequest io;
    struct M68KIoMap *m;
    struct MsgPort *twin_a, *twin_b;
    ULONG port_a, port_b, mio;
    unsigned allocs;

    reset_fixture();
    current_task = &task;

    port_a = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    port_b = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    mio = guest_ioreq(port_a);
    CHECK(port_a && port_b && mio && port_a != port_b, "allocated two guest ports and a request");
    if (!port_a || !port_b || !mio)
        return;
    init_guest_port(port_a, 18);
    init_guest_port(port_b, 21);
    m = open_request(mio, &io, DEV_STD);
    CHECK(m != NULL, "OpenDevice gave the request the twin of port A");
    if (!m)
        return;
    twin_a = io.io_Message.mn_ReplyPort;

    m68k_write32(&ctx, mio + IO_REPLYPORT, port_b);
    CHECK(submit(mio) == m, "SendIO with port B maps the request");
    twin_b = io.io_Message.mn_ReplyPort;
    CHECK(twin_b != NULL, "the native request has a reply port");
    if (!twin_b)
        return;
    CHECK(twin_b != twin_a && twin_b == shadow_lookup(&ctx, port_b),
          "the native request names port B's twin");
    ReplyMsg(&io.io_Message);
    CHECK(task.sigs == (1UL << 21) && collect(m), "the reply signals port B only");
    CHECK(shadow_lookup(&ctx, port_a) == twin_a && twin_a->mp_Flags == PA_SIGNAL &&
          IsListEmpty(&twin_a->mp_MsgList), "port A's twin is untouched");

    /* Back to port A: its twin is found again, nothing new is made. */
    allocs = alloc_count;
    m68k_write32(&ctx, mio + IO_REPLYPORT, port_a);
    CHECK(submit(mio) == m && io.io_Message.mn_ReplyPort == twin_a && alloc_count == allocs,
          "switching back to port A reuses its twin");
    ReplyMsg(&io.io_Message);
    CHECK(collect(m), "the reply is on port A again");
    CHECK(ctx.num_port_twins == 2, "two live port twins are counted");
}

/* -- Test 9: a request the device holds, and the cases that keep the native port -- */
static void test_reply_port_kept(void)
{
    struct Task task = { "holder", TRUE, 0, 0 };
    struct IORequest io;
    struct M68KIoMap *m;
    struct MsgPort *twin_a, *own_port;
    ULONG port_a, port_b, mio;
    UWORD shadows;
    unsigned live;

    reset_fixture();
    current_task = &task;

    port_a = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    port_b = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    mio = guest_ioreq(port_a);
    CHECK(port_a && port_b && mio, "allocated two guest ports and a request");
    if (!port_a || !port_b || !mio)
        return;
    init_guest_port(port_a, 18);
    init_guest_port(port_b, 21);
    m = open_request(mio, &io, DEV_TIMER);
    CHECK(m != NULL, "OpenDevice gave the request the twin of port A");
    if (!m)
        return;
    twin_a = io.io_Message.mn_ReplyPort;

    /* In flight: the device holds the request. */
    CHECK(submit(mio) == m, "SendIO maps the request");
    m68k_write32(&ctx, mio + IO_REPLYPORT, port_b);
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == twin_a &&
          shadow_lookup(&ctx, port_b) == NULL,
          "a request in flight keeps its reply port when submitted again");

    /* Replied but not collected: still pending. */
    ReplyMsg(&io.io_Message);
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == twin_a,
          "a replied request not yet collected keeps its reply port");

    /* Not pending, but CheckIO() says the device still has it. */
    GetMsg(twin_a);
    m->pending = FALSE;
    io.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == twin_a,
          "a request CheckIO() reports busy keeps its reply port");
    io.io_Message.mn_Node.ln_Type = NT_REPLYMSG;

    /* Guest reply port cleared or outside memory. */
    m68k_write32(&ctx, mio + IO_REPLYPORT, 0);
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == twin_a,
          "a zero guest reply port leaves the native one");
    m68k_write32(&ctx, mio + IO_REPLYPORT, ctx.mem_size - 8);
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == twin_a,
          "a guest reply port outside memory leaves the native one");

    /* No native port to be had: the shadow table is full. */
    m68k_write32(&ctx, mio + IO_REPLYPORT, port_b);
    shadows = ctx.num_shadows;
    live = count_live_allocs();
    ctx.num_shadows = M68KEMU_MAX_SHADOWS;
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == twin_a,
          "when no twin can be made the old reply port stays");
    ctx.num_shadows = shadows;
    ctx.shadow_full_logged = FALSE;
    CHECK(count_live_allocs() == live && ctx.num_port_twins == 1,
          "the failed twin leaves no allocation and no count behind");

    /* The bridge's own port: a request opened with no reply port keeps it. */
    own_port = CreateMsgPort();
    CHECK(own_port != NULL, "made the bridge's own port");
    if (!own_port)
        return;
    m->ownport = own_port;
    io.io_Message.mn_ReplyPort = own_port;
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == own_port &&
          shadow_lookup(&ctx, port_b) == NULL,
          "a request on the bridge's own port keeps it");
    m->ownport = NULL;
    io.io_Message.mn_ReplyPort = twin_a;

    /* Once collected, the next submit takes port B. */
    CHECK(io_submit_map(&ctx, mio) == m && io.io_Message.mn_ReplyPort == shadow_lookup(&ctx, port_b) &&
          io.io_Message.mn_ReplyPort != NULL && io.io_Message.mn_ReplyPort != twin_a,
          "an idle request takes the new reply port");
}

/* -- Test 10: num_port_twins guards the walk in M68KEmu_HeapFree() -- */
static void test_port_twin_count(void)
{
    /* static: current_task keeps pointing at it after this test returns */
    static struct Task task = { "counter", TRUE, 0, 0 };
    struct MsgPort stray;
    ULONG b[3], other, lone;
    BOOL own = FALSE;
    int i;

    reset_fixture();
    current_task = &task;

    for (i = 0; i < 3; i++)
    {
        b[i] = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
        if (!b[i])
            break;
        init_guest_port(b[i], (UBYTE)(16 + i));
        m68k_port_twin(&ctx, b[i], &own);
    }
    CHECK(i == 3 && ctx.num_port_twins == 3, "three registered twins are counted");
    if (i != 3)
        return;
    m68k_port_twin(&ctx, b[0], &own);
    CHECK(ctx.num_port_twins == 3, "looking up a known twin does not count it again");

    M68KEmu_HeapFree(&ctx, b[0], 34);
    CHECK(ctx.num_port_twins == 2, "a freed twin is no longer counted");

    /* A removal elsewhere leaves the count high; the next walk sets it right. */
    shadow_remove(&ctx, b[1]);
    CHECK(ctx.num_port_twins == 2, "a twin dropped by shadow_remove() leaves the count high");
    other = M68KEmu_HeapAlloc(&ctx, 64, MEMF_FAST | MEMF_CLEAR);
    CHECK(other != 0, "allocated an unrelated block");
    if (!other)
        return;
    M68KEmu_HeapFree(&ctx, other, 64);
    CHECK(ctx.num_port_twins == 1, "the next walk counts the twins that are left");
    M68KEmu_HeapFree(&ctx, b[2], 34);
    CHECK(ctx.num_port_twins == 0 && shadow_lookup(&ctx, b[2]) == NULL,
          "the last twin goes and the count is zero");

    /* With no twin counted M68KEmu_HeapFree() does not walk shadow_map[]:
       an entry registered behind the counter's back is not seen. */
    lone = M68KEmu_HeapAlloc(&ctx, 34, MEMF_FAST | MEMF_CLEAR);
    CHECK(lone != 0, "allocated another block");
    if (!lone)
        return;
    memset(&stray, 0, sizeof(stray));
    shadow_register(&ctx, lone, &stray, SHADOW_PORT_TWIN);
    M68KEmu_HeapFree(&ctx, lone, 34);
    CHECK(shadow_lookup(&ctx, lone) == &stray, "with a zero count the walk is skipped");
}

int main(void)
{
    test_reused_port_wakes_second_task();
    test_stack_embedded_ports_reused();
    test_inflight_reply_and_iowait_on_disarmed_twin();
    test_stopped_poll_thunk(REPLY_SOON);
    test_stopped_poll_thunk(REPLY_AT_BOUND);
    test_stopped_poll_thunk(REPLY_LATE);
    test_stopped_poll_thunk(BLOCK_ABORT);
    test_scope_and_non_twin_shadows_untouched();
    test_iowait_other_task_on_armed_port();
    test_retired_twins_context_cleanup();
    test_reply_port_reresolved_same_address();
    test_reply_port_reresolved_other_address();
    test_reply_port_kept();
    test_port_twin_count();
    cleanup_all_allocs();
    printf("m68kemu port twin reuse: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
