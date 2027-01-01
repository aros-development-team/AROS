/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exec/types.h>
#define __mayalias __attribute__((__may_alias__))
#include <exec/lists.h>
#include <exec/errors.h>

/* Use the AROS event and I/O layouts with a host reply-port double. */
#define EXEC_PORTS_H
#define UTILITY_HOOKS_H
struct Hook;

#define SIGB_SINGLE 4
#define AROS_UFH2(result, name, a, b) result name(a, b)
#define AROS_UFHA(type, arg, reg) type arg
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT
#define bug(...) ((void)0)

typedef void (*VOID_FUNC)(void);
struct Interrupt
{
    struct Node is_Node;
    APTR is_Data;
    VOID_FUNC is_Code;
};

struct Task
{
    struct Node tc_Node;
    ULONG tc_SigRecvd, tc_SigWait;
    UBYTE tc_State;
    APTR tc_SPLower, tc_SPUpper;
};
struct M68KTaskState
{
    struct Task *task;
    BOOL running;
    UWORD nstash;
    APTR stash[1];
    ULONG handler_port[2];
};
struct SignalSemaphore { struct Task *ss_Owner; WORD ss_QueueCount; };
#include "input_gil_type.inc"
struct MsgPort
{
    struct Node mp_Node;
    UBYTE mp_Flags, mp_SigBit;
    struct Task *mp_SigTask;
    struct List mp_MsgList;
};
struct Process { struct Task pr_Task; struct MsgPort pr_MsgPort; };
struct Message
{
    struct Node mn_Node;
    struct MsgPort *mn_ReplyPort;
    UWORD mn_Length;
};

/* Timer and event layout come from AROS. Keep timeval separate from the
   host libc definition, which uses host-sized fields. */
#define _AROS_TYPES_TIMEVAL_S_H_
#define timeval FixtureTimeVal
struct FixtureTimeVal { ULONG tv_secs, tv_micro; };
#include <devices/timer.h>
#include <devices/inputevent.h>
#undef timeval
#include <devices/input.h>
#include <devices/audio.h>

/* Only the native fields used by the projection are needed for this fixture. */
struct Window { WORD MouseX, MouseY; };
struct Screen { WORD MouseX, MouseY; };
struct IntuitionBase
{
    struct Window *ActiveWindow;
    struct Screen *ActiveScreen;
    WORD MouseX, MouseY;
};

/* The bridge reads the base through the shadow map; a call keeps that visible. */
static void set_active_window(struct IntuitionBase *base, struct Window *window)
{
    base->ActiveWindow = window;
}

#include "m68kemu_offsets.h"
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"
#include "input_setup.inc"

struct M68KInputHandler;
struct M68KChild;
struct InputTestChipset { BOOL irq_active; };
static BOOL m68k_chipset_irq_active_for(const struct InputTestChipset *chip, struct Task *task)
{
    (void)task;
    return chip->irq_active != FALSE;
}
struct M68KEmuContext
{
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct M68KChild *held_children;
    struct M68KInputHandler *input_handlers;
    struct M68KGil gil;
    struct SignalSemaphore input_control;
    struct InputTestChipset chipset;
    struct Task *emu_task, *this_task;
    BOOL main_task_reused;
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    UBYTE *mem;
    ULONG mem_size, m68k_sysbase, m68k_proc;
    UWORD forbid, disable, num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; UBYTE saved_addr_only, exec_task; } shadow_map[6];
    struct MsgPort *owned_ports[1];
    UWORD num_owned_ports;
    BOOL running, faulted, low_guard, trace_calls, trace_end, eng_yield_needed;
};

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *what)
{
    (void)ctx;
    (void)addr;
    (void)what;
    abort();
}

#include "input_memory.inc"

enum { REQUEST = 0x500, OTHER_REQUEST = 0x580, FIRST = 0x600, SECOND = 0x620,
       CODE = 0x700, COOKIE = 0x780, CHILD_CODE = 0x800, INSERT = 0x900,
       SYSBASE = 0x1000, IBASE = 0x1300, WINDOW = 0x1400, SCREEN = 0x1500,
       OTHER_WINDOW = 0x1600, OTHER_SCREEN = 0x1700, GUEST_TASK = 0x1800,
       KEY_OUTPUT = 0x1900, PROGRAM_PORT = M68KEMU_HEAP_BASE,
       HEAP = PROGRAM_PORT + 0x1000, MEMORY_SIZE = HEAP + 0x10000 };
enum { MESSAGE_BYTES = 24, MESSAGE_DATA = 0x1234ABCD, MESSAGE_SIGBIT = 17 };
enum { WINDOW_TYPE = 278, SCREEN_TYPE = 235, TASK_TYPE = 236 };
enum { RETURN_KEY = 0x44, KEY_HISTORY = 0x11223344 };

static unsigned checks, failures, guest_calls, additions, removals, native_blocks, guest_blocks, closes;
static unsigned controls_with_gil, timer_opens;
static BOOL install_fails, prepared, dispatch_before_control;
static struct Task app, child, input_task, *current = &app;
static UBYTE mem[MEMORY_SIZE];
static ULONG heap = HEAP;
static struct Device device, timer_device;
static struct Interrupt *handlers[4];
static unsigned handler_count;
static ULONG seen_code, seen_cookie;
static ULONG seen_window;
static WORD seen_base_x, seen_base_y, seen_win_x, seen_win_y, seen_scr_x, seen_scr_y;
static struct M68KEmuContext *context;
static struct InputEvent *forward(struct M68KEmuContext *ctx, struct InputEvent *head);
static struct InputEvent control_event = { .ie_Class = IECLASS_RAWKEY };
static struct Task *resume_guest;
static struct IORequest *pending_timer, *pending_poll;
static ULONG elapsed_us, deadline_us;
static unsigned lock_wakes, lock_waits, timer_sends;
static enum { YIELD_FIRST, TIMEOUT_FIRST, TIMEOUT_THEN_GRANT, QUEUED_AHEAD, SYNC_WAIT } contention;
static enum {
    REWRITE, IDENTITY, BAD_CHAIN, CYCLE, EAT, PAYLOAD, PAYLOAD_TO_MOUSE, PAYLOAD_DROP,
    MOUSE_TO_PAYLOAD, TIMEOUT,
    KEY_CONVERT, KEY_REFUSE, KEY_POST, KEY_FREE, KEY_FREE_VEC, KEY_FOREIGN_PORT
} mode;
static LONG key_length;
static BOOL key_unchanged, key_refused, message_cleared;
static ULONG handler_message;

static void check(BOOL condition, const char *text)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", text);
    }
}

static struct Task *FindTask(const char *name)
{
    (void)name;
    return current;
}

static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    for (unsigned i = 0; i < M68KEMU_MAX_TASKS; ++i)
        if (ctx->tasks[i].task == task)
            return &ctx->tasks[i];
    return NULL;
}

static void InitSemaphore(struct SignalSemaphore *sem)
{
    sem->ss_Owner = NULL;
    sem->ss_QueueCount = -1;
}

static BOOL AttemptSemaphore(struct SignalSemaphore *sem)
{
    if (sem->ss_Owner)
        return FALSE;
    sem->ss_Owner = current;
    sem->ss_QueueCount = 0;
    return TRUE;
}

static void ReleaseSemaphore(struct SignalSemaphore *sem)
{
    check(sem->ss_Owner == current, "the current native task releases its semaphore");
    InitSemaphore(sem);
}

static void ObtainSemaphore(struct SignalSemaphore *sem)
{
    check(AttemptSemaphore(sem), "the control semaphore is free in this single-task fixture");
}

static unsigned forbid_depth;
static void Forbid(void) { ++forbid_depth; }
static void Permit(void)
{
    check(forbid_depth > 0, "the lock's guard pairs Forbid and Permit");
    --forbid_depth;
}

static void Signal(struct Task *task, ULONG mask)
{
    if (mask == SIGF_M68KEMU)
        ++lock_wakes;   /* a lock handover or a timer reply on the private bit */
    else
        check(current == &input_task && task == &app, "Signal targets the guest task from the input task");
    task->tc_SigRecvd |= mask;
}

static ULONG SetSignal(ULONG signals, ULONG mask)
{
    ULONG old = current->tc_SigRecvd;

    current->tc_SigRecvd = (old & ~mask) | (signals & mask);
    return old;
}

static ULONG Wait(ULONG mask);
static struct IORequest *CheckIO(struct IORequest *io);
static void SendIO(struct IORequest *io);
static void AbortIO(struct IORequest *io);
static LONG WaitIO(struct IORequest *io);

#include "input_gil.inc"

/* The guest side takes and gives the lock through these doubles on the
   real queue. A guest that finds the input task holding it queues and is
   marked as blocked; forward() resumes it once it has been granted. */
static struct M68KGilWaiter guest_waiter;

static void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    struct M68KGil *gil = &ctx->gil;

    gil_lock(gil);
    if (!gil->owner)
    {
        gil->owner = current;
        gil->depth = 1;
    }
    else
    {
        check(gil->owner != current && !resume_guest,
              "the polling guest must wait behind the task granted the lock");
        guest_waiter = (struct M68KGilWaiter){ .task = current };
        gil_enqueue(gil, &guest_waiter);
        resume_guest = current;
    }
    gil_unlock(gil);
}

static void m68k_gil_release(struct M68KEmuContext *ctx)
{
    check(ctx->gil.owner == current && ctx->gil.depth == 1, "the current task releases the program lock");
    ctx->gil.depth = 0;
    gil_give(&ctx->gil);
}

static void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    m68k_gil_release(ctx);
}

static void guest_resume(struct M68KEmuContext *ctx)
{
    if (!resume_guest || !guest_waiter.granted)
        return;
    check(ctx->gil.owner == resume_guest && (resume_guest->tc_SigRecvd & SIGF_M68KEMU),
          "the queued guest is granted the lock and woken");
    /* The guest's own wait for the handover takes the private bit back. */
    resume_guest->tc_SigRecvd &= ~SIGF_M68KEMU;
    ctx->gil.depth = 1;
    resume_guest = NULL;
}

#include "input_yield.inc"

static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{
    return ctx->num_shadows && !strcmp(name, "intuition.library") ? IBASE : 0;
}

const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout window = { .shadow_type = WINDOW_TYPE };
    static const struct M68KStructLayout screen = { .shadow_type = SCREEN_TYPE };
    static const struct M68KStructLayout task = { .shadow_type = TASK_TYPE };

    if (!strcmp(name, "Window"))
        return &window;
    if (!strcmp(name, "Screen"))
        return &screen;
    if (!strcmp(name, "Task"))
        return &task;
    return NULL;
}

#include "input_shadows.inc"

struct CPU { ULONG a[2], d[2]; };
ULONG M68KEmu_GetA(void *cpu, int reg) { return ((struct CPU *)cpu)->a[reg]; }
ULONG M68KEmu_GetD(void *cpu, int reg) { return ((struct CPU *)cpu)->d[reg]; }
static void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    return addr == GUEST_TASK ? &app : NULL;
}
#include "input_signal.inc"

static BOOL callback_key(struct M68KEmuContext *ctx, ULONG code, ULONG first, ULONG second);

static BOOL M68KEmu_PrepareInputCallback(struct M68KEmuContext *ctx)
{
    check(ctx->gil.owner == current && current != &input_task, "CPU storage is prepared by the guest caller");
    prepared = TRUE;
    return TRUE;
}

static void m68k_gt_disp_cleanup(struct M68KEmuContext *ctx)
{
    (void)ctx;
}

static void M68KEmu_FreeInputCallback(struct M68KEmuContext *ctx)
{
    (void)ctx;
    prepared = FALSE;
}

static BOOL M68KEmu_CallInputCallback(struct M68KEmuContext *ctx, ULONG code, const ULONG regs[15], ULONG *result)
{
    ULONG first = regs[8];
    ULONG second = m68k_read32(ctx, first);
    struct CPU cpu = {{0, GUEST_TASK}, {1U << 17}};

    ++guest_calls;
    check(prepared && current == &input_task && ctx->gil.owner == &input_task,
          "guest callback runs under the GIL on the input task");
    seen_code = code;
    seen_cookie = regs[9];
    seen_window = m68k_read32(ctx, IBASE + 52);
    seen_base_y = (WORD)m68k_read16(ctx, IBASE + 68);
    seen_base_x = (WORD)m68k_read16(ctx, IBASE + 70);
    seen_win_y = (WORD)m68k_read16(ctx, WINDOW + 12);
    seen_win_x = (WORD)m68k_read16(ctx, WINDOW + 14);
    seen_scr_y = (WORD)m68k_read16(ctx, SCREEN + 16);
    seen_scr_x = (WORD)m68k_read16(ctx, SCREEN + 18);
    check(regs[14] == ctx->m68k_sysbase, "callback A6 has the guest SysBase");
    *result = first;
    switch (mode)
    {
    case REWRITE:
        check(first && second && !m68k_read32(ctx, second), "guest receives two linked events");
        check(ctx->mem[first + 4] == IECLASS_RAWKEY && ctx->mem[first + 5] == 3 &&
              m68k_read16(ctx, first + 6) == 0x34 && m68k_read16(ctx, first + 8) == 0x8001 &&
              m68k_read32(ctx, first + 10) == 0x11223344 &&
              m68k_read32(ctx, first + 14) == 0x01020304 && m68k_read32(ctx, first + 18) == 999,
              "raw-key fields, history bytes and timestamp use the 68k layout");
        check((WORD)m68k_read16(ctx, second + 10) == -75 &&
              m68k_read16(ctx, second + 12) == 500, "mouse position uses signed 68k coordinates");
        ctx->mem[second + 4] = IECLASS_POINTERPOS;
        ctx->mem[second + 5] = 2;
        m68k_write16(ctx, second + 6, 0x77);
        m68k_write16(ctx, second + 8, 0x22);
        m68k_write16(ctx, second + 10, 123);
        m68k_write16(ctx, second + 12, (UWORD)-456);
        m68k_write32(ctx, second + 14, 14);
        m68k_write32(ctx, second + 18, 27);
        memset(ctx->mem + INSERT, 0, 22);
        ctx->mem[INSERT + 4] = IECLASS_RAWKEY;
        m68k_write16(ctx, INSERT + 6, 0x2b);
        m68k_write32(ctx, INSERT + 10, 0x55667788);
        m68k_write32(ctx, INSERT, second);
        *result = INSERT;
        thunk_exec_Signal(ctx, &cpu);
        return TRUE;
    case BAD_CHAIN:
    case CYCLE:
        m68k_write16(ctx, first + 6, 99);
        m68k_write32(ctx, first, mode == CYCLE ? first : MEMORY_SIZE - 2);
        return TRUE;
    case EAT:
        *result = 0;
        return TRUE;
    case PAYLOAD:
    {
        ULONG payload = m68k_read32(ctx, first + 10);
        check(payload && payload < MEMORY_SIZE - 32 &&
              m68k_read32(ctx, payload) == 0 && m68k_read32(ctx, payload + 28) == 0,
              "tablet payload is guest-readable without exposing native pointers");
        check(m68k_read32(ctx, payload + 12) == 12345 && m68k_read32(ctx, payload + 20) == 40000,
              "tablet scalar fields reach the guest");
        m68k_write32(ctx, payload + 12, 4321);
        return TRUE;
    }
    case PAYLOAD_TO_MOUSE:
        ctx->mem[first + 4] = IECLASS_RAWMOUSE;
        ctx->mem[first + 5] = 0;
        m68k_write16(ctx, first + 10, 31);
        m68k_write16(ctx, first + 12, 47);
        return TRUE;
    case PAYLOAD_DROP:
        m68k_write32(ctx, first + 10, 0);
        return TRUE;
    case MOUSE_TO_PAYLOAD:
        memset(ctx->mem + INSERT, 0, 32);
        m68k_write32(ctx, INSERT + 12, 77);
        m68k_write32(ctx, INSERT + 20, 1000);
        m68k_write32(ctx, INSERT + 24, 2000);
        ctx->mem[first + 4] = IECLASS_NEWPOINTERPOS;
        ctx->mem[first + 5] = IESUBCLASS_NEWTABLET;
        m68k_write32(ctx, first + 10, INSERT);
        return TRUE;
    case TIMEOUT:
        m68k_write16(ctx, first + 6, 99);
        return FALSE;
    case KEY_CONVERT:
    case KEY_REFUSE:
    case KEY_POST:
    case KEY_FREE:
    case KEY_FREE_VEC:
    case KEY_FOREIGN_PORT:
        return callback_key(ctx, code, first, second);
    case IDENTITY:
        return TRUE;
    }
    abort();
}

static APTR AllocVec(size_t bytes, ULONG flags)
{
    (void)flags;
    APTR allocation = calloc(1, bytes);
    if (allocation)
        ++native_blocks;
    return allocation;
}

static void FreeVec(APTR allocation)
{
    if (allocation)
        --native_blocks;
    free(allocation);
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG bytes, ULONG flags)
{
    ULONG addr = heap;
    if (!m68k_in_mem(ctx, addr, bytes))
        return 0;
    if (flags & MEMF_CLEAR)
        memset(ctx->mem + addr, 0, bytes);
    ++guest_blocks;
    heap += (bytes + 7) & ~7U;
    return addr;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG bytes)
{
    check(addr >= HEAP && m68k_in_mem(ctx, addr, bytes), "free a valid guest chain projection");
    --guest_blocks;
}

static void (*control_peer)(void);

static LONG DoIO(struct IORequest *io)
{
    struct Interrupt *handler = ((struct IOStdReq *)io)->io_Data;
    unsigned i = 0;

    check(io->io_Device == &device && io->io_Message.mn_ReplyPort->mp_SigTask == current,
          "handler command borrows the open on a reply port owned by its caller");
    if (context->gil.owner == current)
        ++controls_with_gil;
    if (control_peer)
        control_peer();
    if (dispatch_before_control)
        forward(context, &control_event);
    if (io->io_Command == IND_ADDHANDLER)
    {
        if (install_fails)
            return IOERR_UNITBUSY;
        if (!handler || handler_count == 4)
            return IOERR_BADADDRESS;
        while (i < handler_count && handlers[i]->is_Node.ln_Pri >= handler->is_Node.ln_Pri)
            ++i;
        memmove(handlers + i + 1, handlers + i, (handler_count - i) * sizeof(*handlers));
        handlers[i] = handler;
        ++handler_count;
        ++additions;
        return 0;
    }
    for (i = 0; i < handler_count && handlers[i] != handler; ++i)
        ;
    if (io->io_Command != IND_REMHANDLER || i == handler_count)
        return IOERR_BADADDRESS;
    --handler_count;
    memmove(handlers + i, handlers + i + 1, (handler_count - i) * sizeof(*handlers));
    ++removals;
    return 0;
}

static void ReplyMsg(struct Message *msg)
{
    msg->mn_Node.ln_Type = NT_REPLYMSG;
    ADDTAIL(&msg->mn_ReplyPort->mp_MsgList, &msg->mn_Node);
}

static struct Message *GetMsg(struct MsgPort *port)
{
    return (struct Message *)REMHEAD(&port->mp_MsgList);
}

static void Delay(ULONG ticks) { (void)ticks; }
static void AbortIO(struct IORequest *io)
{
    struct MsgPort *port = io->io_Message.mn_ReplyPort;

    check(io == pending_timer || io == pending_poll, "abort only an outstanding timer request");
    if (io == pending_timer)
        pending_timer = NULL;
    else
        pending_poll = NULL;
    ReplyMsg(&io->io_Message);
    port->mp_SigTask->tc_SigRecvd |= 1UL << port->mp_SigBit;
}

static void expire_next_timer(void)
{
    if (pending_poll)
    {
        ULONG next = elapsed_us + ((struct timerequest *)pending_poll)->tr_time.tv_micro;

        if (next < deadline_us)
        {
            elapsed_us = next;
            AbortIO(pending_poll);
            return;
        }
    }
    elapsed_us = deadline_us;
    AbortIO(pending_timer);
}

/* While the input task sleeps, the owner can reach WaitIO or yield. */
static ULONG Wait(ULONG mask)
{
    struct Task *saved = current;
    struct MsgPort *port = (pending_timer) ? pending_timer->io_Message.mn_ReplyPort : NULL;
    /* Once the child has its turn, the app queues behind the same bid. */
    struct M68KGilWaiter *bid = (contention == QUEUED_AHEAD && resume_guest) ?
                                context->gil.head : context->gil.tail;
    ULONG received;

    ++lock_waits;
    check(current == &input_task && mask == SIGF_M68KEMU && bid && bid->task == &input_task &&
          port && port->mp_SigTask == &input_task &&
          port->mp_SigBit == SIGB_M68KEMU, "wait for the grant and the timer together");
    if (contention == TIMEOUT_THEN_GRANT && pending_timer)
        AbortIO(pending_timer);
    current = context->gil.owner;
    if (contention == SYNC_WAIT && current == &app && current->tc_State == TS_READY)
    {
        current->tc_SigWait = SIGF_INTUITION;
        current->tc_State = TS_WAIT;
    }
    else if (current == &app && current->tc_State == TS_RUN && gil_poll_due(context, 1023, 1024))
        m68k_gil_yield(context);
    current = saved;
    if (!(current->tc_SigRecvd & mask) && pending_timer)
        expire_next_timer();
    received = current->tc_SigRecvd & mask;
    current->tc_SigRecvd &= ~mask;
    return received;
}

static LONG WaitIO(struct IORequest *io)
{
    if (io == pending_timer)
    {
        elapsed_us = deadline_us;
        AbortIO(io);
    }
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        (void)REMOVE(&io->io_Message.mn_Node);
    return io->io_Error;
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    return (io == pending_timer || io == pending_poll) ? NULL : io;
}

static void SendIO(struct IORequest *io)
{
    if (io->io_Device == &timer_device)
    {
        struct timerequest *timer = (struct timerequest *)io;

        ++timer_sends;
        check(current == &input_task && !pending_poll && io != pending_timer &&
              io->io_Command == TR_ADDREQUEST && !timer->tr_time.tv_secs &&
              timer->tr_time.tv_micro > 0 && timer->tr_time.tv_micro <= 20000,
              "lock contention arms a bounded timer on the input task");
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        if (pending_timer)
            pending_poll = io;
        else
        {
            pending_timer = io;
            elapsed_us = 0;
            deadline_us = timer->tr_time.tv_micro;
        }
    }
    else
        DoIO(io);
}

static void BeginIO(struct IORequest *io) { (void)DoIO(io); }

static LONG OpenDevice(const char *name, ULONG unit, struct IORequest *io, ULONG flags)
{
    check(!strcmp(name, TIMERNAME) && unit == UNIT_MICROHZ && !flags &&
          io->io_Message.mn_Length == sizeof(struct timerequest) && current != &input_task,
          "registration opens the timeout timer on the guest caller");
    io->io_Device = &timer_device;
    ++timer_opens;
    return 0;
}

static void CloseDevice(struct IORequest *io)
{
    if (io->io_Device == &timer_device)
    {
        check(io != pending_timer && !io->io_Message.mn_ReplyPort, "close a drained timer");
        --timer_opens;
    }
    else
        ++closes;
}

static void DeleteMsgPort(struct MsgPort *port) { (void)port; abort(); }

static struct M68KIoMap *io_find(struct M68KEmuContext *ctx, ULONG addr)
{
    for (unsigned i = 0; i < M68KEMU_MAX_IOREQS; ++i)
        if (ctx->ioreqs[i].native && ctx->ioreqs[i].m68k == addr)
            return &ctx->ioreqs[i];
    return NULL;
}

static struct M68KIoMap *io_submit_map(struct M68KEmuContext *ctx, ULONG addr)
{
    return io_find(ctx, addr);
}

static struct M68KIoMap *io_submit_async(struct M68KEmuContext *ctx, ULONG addr,
                                        IPTR *result)
{
    (void)result;
    return io_submit_map(ctx, addr);
}

static BOOL audio_copy_done(const struct M68KIoMap *m)
{
    (void)m;
    return FALSE;
}

static ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, APTR native)
{
    for (unsigned i = 0; i < 2; ++i)
        if (ctx->ioreqs[i].native == native)
            return ctx->ioreqs[i].m68k;
    return 0;
}

static void m68k_ioreq_out(struct M68KEmuContext *ctx, APTR native)
{
    struct IORequest *io = native;
    struct M68KIoMap *m = ctx->ioreqs[0].native == io ? &ctx->ioreqs[0] : &ctx->ioreqs[1];
    ctx->mem[m->m68k + IO_FLAGS] = io->io_Flags;
    ctx->mem[m->m68k + IO_ERROR] = (UBYTE)io->io_Error;
    ctx->mem[m->m68k + IO_MSGTYPE] = io->io_Message.mn_Node.ln_Type;
    m->pending = FALSE;
}

static void audio_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    (void)ctx;
    (void)m;
    (void)flags;
    abort();
}

static void io_port_task(struct MsgPort *port, struct Task *task)
{
    (void)port;
    (void)task;
}

static void audio_close(struct M68KEmuContext *ctx, struct M68KIoMap *m, BOOL teardown)
{
    (void)ctx;
    (void)m;
    (void)teardown;
    abort();
}

static LONG io_wait(struct M68KEmuContext *ctx, struct M68KIoMap *m, ULONG addr, BOOL *mine)
{
    (void)ctx;
    (void)addr;
    *mine = TRUE;
    return WaitIO(m->native);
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
    return FALSE;
}

static void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot)
{
    (void)ctx;
    (void)slot;
}

static BOOL m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io)
{
    (void)ctx;
    (void)io;
    return FALSE;
}

static void m68k_paula_free(struct M68KEmuContext *ctx)
{
    (void)ctx;
}

static void audio_discard_write_msg(struct Message *msg)
{
    (void)msg;
}

static void audio_mirror_unported_start(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    (void)ctx;
    (void)m;
}

static void io_release(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    (void)ctx;
    FreeVec(m->native);
    if (m->ownport)
        FreeVec(m->ownport);
    memset(m, 0, sizeof(*m));
}

static void Disable(void) {}
static void Enable(void) {}
static void Remove(struct Node *node) { (void)REMOVE(node); }

/* The console slot here is only a library base for RawKeyConvert. */
static void m68k_console_unit_out(const struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    (void)ctx; (void)m;
    abort();
}
static void m68k_console_unit_free(const struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    (void)ctx; (void)m;
    abort();
}
#include "input_bridge.inc"

static void wait_during_control(void)
{
    struct CPU cpu = {{0, OTHER_REQUEST}, {0}};
    control_peer = NULL;
    check(context->ioreqs[1].waiting && !context->ioreqs[1].queued &&
          !m68k_CheckIO(context, &cpu) && (LONG)m68k_WaitIO(context, &cpu) == IOERR_NOCMD,
          "a peer cannot see or collect an open's handler command before it posts");
}

static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG addr)
{
    ctx->this_task = task;
    m68k_write32(ctx, ctx->m68k_sysbase + M68K_EXECBASE_THISTASK, addr);
}
static void m68k_chipset_irq_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; (void)task; }
static void m68k_blitter_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; (void)task; }
static void m68k_ts_timers_free(struct M68KTaskState *ts) { (void)ts; }
static void m68k_devices_task_end(struct M68KEmuContext *ctx, struct Task *task,
                                  struct MsgPort *proc_port)
{ (void)ctx; (void)task; (void)proc_port; }
static void m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }
static void M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }

static void FreeMem(APTR block, IPTR size) { (void)block; (void)size; abort(); }
#include "input_lifetime.inc"

static struct M68KFileHandle *m68k_fh_port(struct M68KEmuContext *ctx, ULONG port)
{
    (void)ctx;
    (void)port;
    return NULL;
}

static BOOL m68k_port_has_twin(struct M68KEmuContext *ctx, ULONG port)
{
    (void)ctx;
    (void)port;
    return FALSE;
}

static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    msg->mn_Node.ln_Type = NT_MESSAGE;
    ADDTAIL(&port->mp_MsgList, &msg->mn_Node);
    Signal(port->mp_SigTask, 1UL << port->mp_SigBit);
}

#include "input_ports.inc"
static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take)
{ (void)ctx; (void)slot; (void)take; return FALSE; }
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi) { (void)ctx; (void)mi; }

#include "input_exec_memory.inc"

static void CopyMem(const void *src, void *dst, ULONG len) { memcpy(dst, src, len); }

static LONG RawKeyConvert(const struct InputEvent *event, STRPTR buffer, LONG len, APTR keymap)
{
    if (len < 1 || keymap || event->ie_NextEvent || event->ie_Class != IECLASS_RAWKEY ||
        event->ie_SubClass != 3 || event->ie_Code != RETURN_KEY || event->ie_Qualifier != 0 ||
        event->ie_Prev1DownCode != 0x11 || event->ie_Prev1DownQual != 0x22 ||
        event->ie_Prev2DownCode != 0x33 || event->ie_Prev2DownQual != 0x44)
        return -1;
    buffer[0] = '\r';
    return 1;
}

#include "input_console.inc"

static const struct M68KThunkEntry *console_entry(IPTR (*thunk)(struct M68KEmuContext *, void *))
{
    static const struct M68KFakeLibBase console = {
        .thunks = dev_console_tab,
        .num_thunks = sizeof(dev_console_tab) / sizeof(dev_console_tab[0]),
        .name = "console.device"
    };

    for (ULONG i = 0; i < console.num_thunks; i++)
        if (console.thunks[i].thunk == thunk)
            return input_thunk_entry(&console, console.thunks[i].lvo, FALSE);
    abort();
}

static BOOL callback_message(struct M68KEmuContext *ctx, ULONG first)
{
    static const struct M68KThunkEntry manual[] = {
        {198, thunk_exec_AllocMem}, {210, thunk_exec_FreeMem},
        {684, thunk_exec_AllocVec}, {690, thunk_exec_FreeVec}
    };
    static const struct M68KFakeLibBase exec = {
        .m68k_addr = SYSBASE, .name = "exec.library", .thunks = manual,
        .num_thunks = sizeof(manual) / sizeof(manual[0])
    };
    struct CPU cpu = {{0}, {MESSAGE_BYTES, MEMF_PUBLIC | MEMF_CLEAR}};
    BOOL vec = mode == KEY_FREE_VEC;
    const struct M68KThunkEntry *entry = input_thunk_entry(&exec, (vec) ? 684 : 198, FALSE);

    message_cleared = FALSE;
    if (!entry || !m68k_in_mem(ctx, heap, MESSAGE_BYTES))
        return FALSE;
    ctx->mem[heap + M68K_SIZEOF_MESSAGE] = 0xff;
    if (!(handler_message = (ULONG)entry->thunk(ctx, &cpu)))
        return FALSE;
    message_cleared = m68k_read32(ctx, handler_message + M68K_SIZEOF_MESSAGE) == 0;
    cpu.a[1] = handler_message;
    m68k_write16(ctx, first + IE_CODE, 0);
    if (mode == KEY_FREE || vec)
    {
        entry = input_thunk_entry(&exec, (vec) ? 690 : 210, FALSE);
        if (!entry)
            return FALSE;
        entry->thunk(ctx, &cpu);
        handler_message = 0;
        return TRUE;
    }

    m68k_write16(ctx, handler_message + M68K_SIZEOF_MESSAGE - 2, MESSAGE_BYTES);
    m68k_write32(ctx, handler_message + M68K_SIZEOF_MESSAGE, MESSAGE_DATA);
    cpu.a[0] = PROGRAM_PORT;
    entry = input_thunk_entry(&exec, 366, FALSE);
    return entry && entry->thunk(ctx, &cpu);
}

static BOOL callback_key(struct M68KEmuContext *ctx, ULONG code, ULONG first, ULONG second)
{
    if (code == CODE)
    {
        key_unchanged = first && second && m68k_read32(ctx, second + IE_NEXT) == 0 &&
            ctx->mem[first + IE_CLASS] == IECLASS_RAWKEY && ctx->mem[first + IE_SUBCLASS] == 3 &&
            m68k_read16(ctx, first + IE_CODE) == RETURN_KEY &&
            m68k_read16(ctx, first + IE_QUALIFIER) == 0 &&
            m68k_read32(ctx, first + IE_POSITION) == KEY_HISTORY &&
            ctx->mem[second + IE_CLASS] == IECLASS_RAWMOUSE;
        return TRUE;
    }

    const struct M68KThunkEntry *entry = console_entry(con_RawKeyConvert);
    if (!entry)
        return FALSE;
    struct CPU cpu = {{first, KEY_OUTPUT}, {0, 1}};
    key_length = (LONG)entry->thunk(ctx, &cpu);
    if (mode == KEY_POST || mode == KEY_FREE || mode == KEY_FREE_VEC || mode == KEY_FOREIGN_PORT)
        return callback_message(ctx, first);
    if (mode != KEY_REFUSE)
        return TRUE;

    m68k_write16(ctx, first + IE_CODE, 0);
    entry = console_entry(dev_BeginIO);
    if (!entry)
    {
        key_refused = TRUE;
        return FALSE;
    }
    entry->thunk(ctx, &cpu);
    return TRUE;
}

static void open_request(struct M68KEmuContext *ctx, ULONG addr, unsigned slot, struct MsgPort *port)
{
    struct IOStdReq *req = AllocVec(sizeof(*req), MEMF_CLEAR);
    req->io_Device = &device;
    req->io_Message.mn_ReplyPort = port;
    ctx->ioreqs[slot].native = (struct IORequest *)req;
    ctx->ioreqs[slot].m68k = addr;
    ctx->ioreqs[slot].kind = DEV_INPUT;
}

static LONG control(struct M68KEmuContext *ctx, struct CPU *cpu, UWORD cmd, ULONG handler)
{
    ULONG req = cpu->a[1];
    m68k_write16(ctx, req + IO_COMMAND, cmd);
    m68k_write32(ctx, req + IO_DATA, handler);
    LONG result = (LONG)m68k_DoIO(ctx, cpu);
    struct M68KIoMap *m = io_find(ctx, req);
    check(!m || !m->waiters, "handler DoIO releases its hold");
    return result;
}

static struct InputEvent *forward(struct M68KEmuContext *ctx, struct InputEvent *head)
{
    typedef struct InputEvent *(*NativeHandler)(struct InputEvent *, APTR);
    struct Task *saved = current;

    current = &input_task;
    for (unsigned i = 0; i < handler_count; ++i)
        head = ((NativeHandler)handlers[i]->is_Code)(head, handlers[i]->is_Data);
    check(ctx->gil.owner != &input_task, "callback has released the GIL");
    current = saved;
    guest_resume(ctx);
    return head;
}

static void check_post(struct M68KEmuContext *ctx, struct InputEvent *key, struct MsgPort *native)
{
    unsigned before = guest_blocks;
    ULONG msg;

    mode = KEY_POST;
    handler_message = 0;
    app.tc_SigRecvd = 0;
    check(forward(ctx, key) == key && key->ie_Code == 0 &&
          app.tc_SigRecvd == (1UL << MESSAGE_SIGBIT), "PutMsg wakes the program after queuing");
    key->ie_Code = RETURN_KEY;
    m68k_gil_obtain(ctx);
    if (native)
    {
        struct M68KCarrier *carrier = (struct M68KCarrier *)GetMsg(native);

        msg = (carrier && carrier->type == NT_MESSAGE) ? carrier->mmsg : 0;
        FreeVec(carrier);
    }
    else
        msg = m68k_port_getmsg(ctx, PROGRAM_PORT);
    check(msg && msg == handler_message && message_cleared &&
          ctx->mem[msg + LN_TYPE] == NT_MESSAGE &&
          m68k_read16(ctx, msg + M68K_SIZEOF_MESSAGE - 2) == MESSAGE_BYTES &&
          m68k_read32(ctx, msg + M68K_SIZEOF_MESSAGE) == MESSAGE_DATA,
          "the program receives the 24-byte message and its payload");
    if (msg)
    {
        struct CPU cpu = {{0, msg}, {MESSAGE_BYTES}};

        thunk_exec_FreeMem(ctx, &cpu);
    }
    check(msg && guest_blocks == before, "the receiving program task frees the input allocation");
    m68k_gil_release(ctx);
}

static void check_shortcut_messages(struct M68KEmuContext *ctx, struct InputEvent *key)
{
    unsigned before = guest_blocks;
    static struct MsgPort native;
    ULONG list = PROGRAM_PORT + MP_LIST;

    ctx->shadow_map[0].m68k_addr = GUEST_TASK;
    ctx->shadow_map[0].native_ptr = &app;
    ctx->num_shadows = 1;
    ctx->mem[PROGRAM_PORT + MP_FLAGS] = PA_SIGNAL;
    ctx->mem[PROGRAM_PORT + MP_SIGBIT] = MESSAGE_SIGBIT;
    m68k_write32(ctx, PROGRAM_PORT + MP_SIGTASK, GUEST_TASK);
    m68k_write32(ctx, list, list + 4);
    m68k_write32(ctx, list + 8, list);
    check_post(ctx, key, NULL);

    native.mp_SigTask = &app;
    native.mp_SigBit = MESSAGE_SIGBIT;
    NEWLIST(&native.mp_MsgList);
    ctx->shadow_map[1].m68k_addr = PROGRAM_PORT;
    ctx->shadow_map[1].native_ptr = &native;
    ctx->num_shadows = 2;
    ctx->owned_ports[0] = &native;
    ctx->num_owned_ports = 1;
    check_post(ctx, key, &native);

    ctx->num_owned_ports = 0;
    mode = KEY_FOREIGN_PORT;
    handler_message = 0;
    app.tc_SigRecvd = 0;
    check(forward(ctx, key) == key && key->ie_Code == RETURN_KEY && handler_message &&
          !app.tc_SigRecvd && IsMsgPortEmpty(&native),
          "a foreign port ends the handler after allocation and passes the chain through");
    m68k_gil_obtain(ctx);
    if (handler_message)
        M68KEmu_HeapFree(ctx, handler_message, MESSAGE_BYTES);
    ctx->num_shadows = 0;
    m68k_gil_release(ctx);

    mode = KEY_FREE;
    handler_message = 0;
    check(forward(ctx, key) == key && guest_blocks == before && !handler_message &&
          message_cleared && key->ie_Code == 0, "the handler frees its allocation and finishes");
    key->ie_Code = RETURN_KEY;
    mode = KEY_FREE_VEC;
    check(forward(ctx, key) == key && guest_blocks == before && !handler_message &&
          message_cleared && key->ie_Code == 0, "the handler can allocate and free with Vec calls");
}

static void check_key_conversion(struct M68KEmuContext *ctx)
{
    struct IORequest console = { .io_Device = &device };
    struct InputEvent mouse = { .ie_Class = IECLASS_RAWMOUSE };
    struct InputEvent key = {
        .ie_NextEvent = &mouse, .ie_Class = IECLASS_RAWKEY, .ie_SubClass = 3,
        .ie_Code = RETURN_KEY, .ie_Prev1DownCode = 0x11, .ie_Prev1DownQual = 0x22,
        .ie_Prev2DownCode = 0x33, .ie_Prev2DownQual = 0x44
    };
    struct M68KIoMap *slot = &ctx->ioreqs[2];

    slot->native = &console;
    slot->kind = DEV_CONSOLE;
    m68k_gil_release(ctx);
    mode = KEY_CONVERT;
    key_length = 0;
    key_unchanged = FALSE;
    ctx->mem[KEY_OUTPUT] = 0;
    check(forward(ctx, &key) == &key && key_length == 1 && ctx->mem[KEY_OUTPUT] == '\r' &&
          key_unchanged && key.ie_NextEvent == &mouse && !mouse.ie_NextEvent,
          "RawKeyConvert returns a character and the next handler receives the original chain");

    mode = KEY_REFUSE;
    key_length = 0;
    key_unchanged = key_refused = FALSE;
    ctx->mem[KEY_OUTPUT] = 0;
    check(forward(ctx, &key) == &key && key_length == 1 && ctx->mem[KEY_OUTPUT] == '\r' &&
          key_refused && key_unchanged && key.ie_Code == RETURN_KEY,
          "BeginIO after RawKeyConvert ends the callback before its event change is applied");

    check_shortcut_messages(ctx, &key);
    m68k_gil_obtain(ctx);
    *slot = (struct M68KIoMap){0};
}

static void check_no_bid(struct M68KEmuContext *ctx, struct InputEvent *head, const char *text)
{
    struct InputEvent *next = head->ie_NextEvent;
    UBYTE head_class = head->ie_Class, next_class = (next) ? next->ie_Class : IECLASS_NULL;
    unsigned calls = guest_calls, sends = timer_sends, waits = lock_waits;
    struct InputEvent *result = forward(ctx, head);

    check(result == head && head->ie_NextEvent == next && head->ie_Class == head_class &&
          (!next || (!next->ie_NextEvent && next->ie_Class == next_class)) &&
          guest_calls == calls && timer_sends == sends && lock_waits == waits &&
          ctx->gil.owner == current && ctx->gil.depth == 1 && !ctx->gil.head && !ctx->gil.tail &&
          !resume_guest && !pending_timer, text);
}

/* HandleIntuiActions runs ActivateWindow and signals the caller before
   IntuiInputHandler links the original event into its return chain. */
static struct InputEvent *activate_window(struct InputEvent *head, APTR data)
{
    struct InputEvent *active = data;

    active->ie_Class = IECLASS_EVENT;
    active->ie_Code = IECODE_NEWACTIVE;
    app.tc_SigRecvd |= SIGF_INTUITION;
    app.tc_State = TS_READY;
    active->ie_NextEvent = head;
    return active;
}

static void check_after_intuition(struct M68KEmuContext *ctx, struct InputEvent *event)
{
    struct InputEvent active = {0};
    struct Interrupt intuition = { .is_Code = (VOID_FUNC)activate_window, .is_Data = &active };
    unsigned calls = guest_calls, sends = timer_sends, waits = lock_waits;

    handlers[1] = handlers[0];
    handlers[0] = &intuition;
    handler_count++;
    struct InputEvent *result = forward(ctx, event);
    handler_count--;
    handlers[0] = handlers[1];
    handlers[1] = NULL;
    check(result == &active && active.ie_Class == IECLASS_EVENT &&
          active.ie_Code == IECODE_NEWACTIVE && active.ie_NextEvent == event &&
          event->ie_Class == IECLASS_NULL && !event->ie_NextEvent &&
          guest_calls == calls && timer_sends == sends && lock_waits == waits &&
          ctx->gil.owner == &app && ctx->gil.depth == 1 && !ctx->gil.head && !ctx->gil.tail &&
          !resume_guest && !pending_timer,
          "the lower handler passes NEWACTIVE and the original event on before the DoIO reply");
}

static struct InputEvent *copy_event(struct InputEvent *head, APTR data)
{
    return memcpy(data, head, sizeof(*head));
}

static struct InputEvent *finish_action(struct InputEvent *head, APTR data)
{
    BOOL *waiting = data;

    *waiting = app.tc_State == TS_WAIT && app.tc_SigWait == SIGF_INTUITION;
    app.tc_SigRecvd |= SIGF_INTUITION;
    app.tc_State = TS_READY;
    return head;
}

static void check_before_intuition(struct M68KEmuContext *ctx, struct InputEvent *event)
{
    static struct InputEvent copy;
    BOOL waiting = FALSE;
    struct Interrupt cx = { .is_Code = (VOID_FUNC)copy_event, .is_Data = &copy };
    struct Interrupt intuition = { .is_Code = (VOID_FUNC)finish_action, .is_Data = &waiting };
    struct Interrupt *bridge = handlers[0];
    BYTE priority = bridge->is_Node.ln_Pri;
    unsigned calls = guest_calls, waits = lock_waits;

    /* CxTree replaces the caller's stack event before the bridge runs. */
    cx.is_Node.ln_Pri = 53;
    bridge->is_Node.ln_Pri = 51;
    intuition.is_Node.ln_Pri = 50;
    handlers[0] = &cx;
    handlers[1] = bridge;
    handlers[2] = &intuition;
    handler_count = 3;
    contention = SYNC_WAIT;
    struct InputEvent *result = forward(ctx, event);
    contention = TIMEOUT_FIRST;
    handler_count = 1;
    handlers[0] = bridge;
    handlers[1] = handlers[2] = NULL;
    bridge->is_Node.ln_Pri = priority;

    check(waiting && lock_waits > waits && elapsed_us > 0 && elapsed_us < deadline_us / 4 &&
          result == &copy && !memcmp(&copy, event, sizeof(copy)) &&
          guest_calls == calls && ctx->gil.owner == &app &&
          ctx->gil.depth == 1 && !ctx->gil.head && !ctx->gil.tail && !resume_guest &&
          !pending_timer && !pending_poll && !(input_task.tc_SigRecvd & SIGF_M68KEMU),
          "the higher handler returns the copy promptly when the sender reaches WaitIO");
    app.tc_SigRecvd &= ~SIGF_INTUITION;
}

static void check_sync_action(struct M68KEmuContext *ctx)
{
    struct InputEvent event = { .ie_Class = IECLASS_NULL };
    struct InputEvent key = { .ie_Class = IECLASS_RAWKEY };

    mode = IDENTITY;
    contention = TIMEOUT_FIRST;
    m68k_gil_release(ctx);
    current = &child;
    m68k_gil_obtain(ctx);
    child.tc_State = TS_WAIT;
    child.tc_SigWait = SIGF_INTUITION;
    check_no_bid(ctx, &key, "the owner waits for Intuition even if the installer does not");
    child.tc_State = TS_RUN;
    child.tc_SigWait = 0;
    m68k_gil_release(ctx);
    current = &app;
    m68k_gil_obtain(ctx);

    app.tc_State = TS_READY;
    app.tc_SPLower = &event;
    app.tc_SPUpper = &event + 1;
    event.ie_NextEvent = &key;
    check_no_bid(ctx, &event, "no bid when input preempts the sender before Wait");
    event.ie_NextEvent = NULL;
    check_before_intuition(ctx, &event);
    app.tc_State = TS_WAIT;
    app.tc_SigWait = SIGF_INTUITION;
    check_after_intuition(ctx, &event);
    check_no_bid(ctx, &key, "the wakeup is pending even if the original event was removed");
    app.tc_SigRecvd &= ~SIGF_INTUITION;
    app.tc_SPLower = app.tc_SPUpper = NULL;
    app.tc_State = TS_RUN;
    app.tc_SigWait = 0;
}

static void check_null_events(struct M68KEmuContext *ctx)
{
    struct InputEvent event = { .ie_Class = IECLASS_NULL };

    /* A stale wait mask does not prevent the normal handoff. */
    app.tc_State = TS_RUN;
    app.tc_SigWait = SIGF_INTUITION;
    mode = EAT;
    contention = YIELD_FIRST;
    unsigned calls = guest_calls;
    check(forward(ctx, &event) == NULL && guest_calls == calls + 1,
          "a running owner yields for an unrelated null event");
    app.tc_SigWait = 0;
    mode = IDENTITY;
    m68k_gil_release(ctx);
    calls = guest_calls;
    check(forward(ctx, &event) == &event && guest_calls == calls + 1,
          "a null event still reaches the handler when the lock is free");
    m68k_gil_obtain(ctx);
}

static void check_reused_task_handler(struct M68KEmuContext *ctx, struct CPU *cpu)
{
    unsigned before = guest_calls;
    struct InputEvent key = { .ie_Class = IECLASS_RAWKEY };

    m68k_gil_obtain(ctx);
    ctx->running = FALSE;
    m68k_ts_drop(ctx);
    m68k_process_forget(ctx, &app);
    /* This fixture has no native process creation or Process shadows. */
    ctx->tasks[2] = (struct M68KTaskState){ .task = &app, .running = TRUE };
    LONG result = control(ctx, cpu, IND_ADDHANDLER, SECOND);
    m68k_gil_release(ctx);

    mode = EAT;
    check(result == 0 && handler_count == 1 && forward(ctx, &key) == NULL &&
          guest_calls == before + 1 && seen_code == CHILD_CODE,
          "the process at the first task's old address receives one event");
    m68k_input_cleanup(ctx);
}

int main(void)
{
    struct M68KEmuContext ctx = {
        .mem = mem, .mem_size = sizeof(mem), .running = TRUE, .emu_task = &app,
        .m68k_sysbase = SYSBASE,
        .tasks = { { .task = &app, .running = TRUE }, { .task = &child, .running = TRUE } }
    };
    struct CPU cpu = {{0, REQUEST}, {0}};
    struct MsgPort port = {0};
    struct Message second_reply = { .mn_ReplyPort = &port }, *reply;
    struct InputEvent key = {
        .ie_Class = IECLASS_RAWKEY, .ie_SubClass = 3, .ie_Code = 0x34, .ie_Qualifier = 0x8001,
        .ie_TimeStamp = {0x01020304, 999}
    }, mouse = { .ie_Class = IECLASS_RAWMOUSE }, *out;
    struct IENewTablet tablet = {0};
    static char hook_storage;
    struct Hook *tablet_hook = (struct Hook *)&hook_storage;
    struct TagItem tags[] = {{0, 0}};
    struct Screen scr = { .MouseX = 701, .MouseY = -30 };
    struct Window win = { .MouseX = -11, .MouseY = 29 }, unknown = {0};
    struct IntuitionBase ibase = { .ActiveWindow = &win, .ActiveScreen = &scr, .MouseX = 735, .MouseY = -3 };
    struct M68KGilWaiter child_waiter = { .task = &child };
    unsigned before;

    context = &ctx;
    NEWLIST(&port.mp_MsgList);
    m68k_input_init(&ctx);
    m68k_gil_obtain(&ctx);
    check(!gil_poll_due(&ctx, 1023, 1024) && gil_poll_due(&ctx, 65535, 65536),
          "programs without an input handler keep the existing yield interval");
    open_request(&ctx, REQUEST, 0, &port);
    open_request(&ctx, OTHER_REQUEST, 1, &port);
    mem[FIRST + 9] = (UBYTE)-15;
    m68k_write32(&ctx, FIRST + 14, COOKIE);
    m68k_write32(&ctx, FIRST + 18, CODE);
    mem[SECOND + 9] = 20;
    m68k_write32(&ctx, SECOND + 14, COOKIE);
    m68k_write32(&ctx, SECOND + 18, CHILD_CODE);

    check(control(&ctx, &cpu, IND_ADDHANDLER, FIRST) == 0 && (BYTE)mem[REQUEST + IO_ERROR] == 0,
          "IND_ADDHANDLER completes through DoIO");
    check(handler_count == 1 && additions == 1, "DoIO actually registers a native handler");
    check(!((struct IOStdReq *)ctx.ioreqs[0].native)->io_Data,
          "the request twin never carries the program's interrupt");
    if (handler_count != 1)
        goto finish;
    check(handlers[0]->is_Node.ln_Pri == -15 && handlers[0]->is_Node.ln_Type == NT_INTERRUPT,
          "native interrupt keeps signed guest priority and node type");
    check(control(&ctx, &cpu, IND_ADDHANDLER, FIRST) == IOERR_UNITBUSY && additions == 1,
          "duplicate add cannot enqueue the same guest interrupt again");
    check(control(&ctx, &cpu, IND_REMHANDLER, SECOND) == IOERR_BADADDRESS && removals == 0,
          "an unknown remove never reaches native Remove");
    check(control(&ctx, &cpu, IND_ADDHANDLER, MEMORY_SIZE - 2) == IOERR_BADADDRESS,
          "out-of-range guest Interrupt is rejected");
    install_fails = TRUE;
    check(control(&ctx, &cpu, IND_ADDHANDLER, SECOND) == IOERR_UNITBUSY &&
          handler_count == 1 && guest_blocks == 1, "native registration failure rolls back");
    install_fails = FALSE;

    check_sync_action(&ctx);
    check_null_events(&ctx);

    key.ie_Prev1DownCode = 0x11;
    key.ie_Prev1DownQual = 0x22;
    key.ie_Prev2DownCode = 0x33;
    key.ie_Prev2DownQual = 0x44;
    key.ie_NextEvent = &mouse;
    mouse.ie_X = -75;
    mouse.ie_Y = 500;

    mode = EAT;
    contention = YIELD_FIRST;
    before = guest_calls;
    check(forward(&ctx, &key) == NULL && guest_calls == before + 1 &&
          ctx.gil.owner == &app && ctx.gil.depth == 1 && !ctx.gil.head && !resume_guest,
          "the polling guest yields its GIL and the handler consumes the event synchronously");
    check(seen_code == CODE && seen_cookie == COOKIE, "the initial handler receives its registered entry and data");

    ctx.forbid = 1;
    contention = TIMEOUT_FIRST;
    before = guest_calls;
    check(forward(&ctx, &key) == &key && guest_calls == before &&
          ctx.gil.owner == &app && !ctx.gil.head && !ctx.gil.tail && !pending_timer,
          "a guest that cannot yield times out and leaves the original chain and lock intact");
    ctx.forbid = 0;
    contention = TIMEOUT_THEN_GRANT;
    check(forward(&ctx, &key) == &key && guest_calls == before &&
          ctx.gil.owner == &app && ctx.gil.depth == 1 && !ctx.gil.head && !resume_guest && !pending_timer,
          "a grant racing a timeout is released without running a late callback");

    /* A program task already queued keeps its turn: the guest's yield goes
       to it, and the bid that times out leaves the queue from the front,
       with the guest that queued behind it next. */
    contention = QUEUED_AHEAD;
    gil_lock(&ctx.gil);
    gil_enqueue(&ctx.gil, &child_waiter);
    gil_unlock(&ctx.gil);
    check(forward(&ctx, &key) == &key && guest_calls == before && ctx.gil.owner == &child &&
          ctx.gil.head == &guest_waiter && ctx.gil.tail == &guest_waiter && !guest_waiter.next &&
          resume_guest == &app && !pending_timer,
          "a bid behind a queued task neither overtakes it nor stays queued after its timeout");
    current = &child;
    ctx.gil.depth = 1;
    m68k_gil_release(&ctx);
    current = &app;
    guest_resume(&ctx);
    check(ctx.gil.owner == &app && ctx.gil.depth == 1 && !ctx.gil.head && !ctx.gil.tail && !resume_guest,
          "the queued task hands the lock on to the guest behind the withdrawn bid");

    /* The same with the owner in Forbid: the bid leaves from the tail. */
    ctx.forbid = 1;
    child_waiter = (struct M68KGilWaiter){ .task = &child };
    gil_lock(&ctx.gil);
    gil_enqueue(&ctx.gil, &child_waiter);
    gil_unlock(&ctx.gil);
    check(forward(&ctx, &key) == &key && guest_calls == before && ctx.gil.owner == &app &&
          ctx.gil.head == &child_waiter && ctx.gil.tail == &child_waiter && !child_waiter.next &&
          !child_waiter.granted && !pending_timer,
          "a bid that times out at the tail leaves the task ahead of it queued");
    gil_lock(&ctx.gil);
    ctx.gil.head = ctx.gil.tail = NULL;
    gil_unlock(&ctx.gil);
    ctx.forbid = 0;
    check(!forbid_depth, "every guard of the lock has been left");

    contention = YIELD_FIRST;
    m68k_gil_release(&ctx);

    mode = IDENTITY;
    m68k_write32(&ctx, FIRST + 18, CHILD_CODE);
    m68k_write32(&ctx, FIRST + 14, 0xfedcba98);
    check(forward(&ctx, &key) == &key && seen_code == CHILD_CODE && seen_cookie == 0xfedcba98,
          "dispatch reloads both fields after patching an installed Interrupt");
    before = guest_calls;
    const ULONG invalid_code[] = {0, CODE + 1, MEMORY_SIZE - 2, 0xfffffffe};
    for (unsigned i = 0; i < sizeof(invalid_code) / sizeof(invalid_code[0]); ++i)
    {
        m68k_write32(&ctx, FIRST + 18, invalid_code[i]);
        check(forward(&ctx, &key) == &key && guest_calls == before,
              "an invalid live is_Code passes the original chain through");
    }
    m68k_write32(&ctx, FIRST + 18, CODE);
    m68k_write32(&ctx, FIRST + 14, COOKIE);
    ctx.mem_size = FIRST + 20;
    check(forward(&ctx, &key) == &key && guest_calls == before,
          "dispatch revalidates the full guest Interrupt");
    ctx.mem_size = sizeof(mem);

    ctx.shadow_map[0].m68k_addr = IBASE;
    ctx.shadow_map[0].native_ptr = &ibase;
    ctx.shadow_map[1].m68k_addr = WINDOW;
    ctx.shadow_map[1].native_ptr = &win;
    ctx.shadow_map[1].type = M68K_SHADOW_WINDOW;
    ctx.shadow_map[2].m68k_addr = SCREEN;
    ctx.shadow_map[2].native_ptr = &scr;
    ctx.shadow_map[2].type = M68K_SHADOW_SCREEN;
    ctx.shadow_map[3].m68k_addr = GUEST_TASK;
    ctx.shadow_map[3].native_ptr = &unknown;
    ctx.shadow_map[3].type = SCREEN_TYPE;
    ctx.shadow_map[4].m68k_addr = OTHER_WINDOW;
    ctx.shadow_map[4].native_ptr = &win;
    ctx.shadow_map[4].type = WINDOW_TYPE;
    ctx.shadow_map[5].m68k_addr = OTHER_SCREEN;
    ctx.shadow_map[5].native_ptr = &scr;
    ctx.shadow_map[5].type = SCREEN_TYPE;
    ctx.num_shadows = 6;
    m68k_write32(&ctx, IBASE + 52, GUEST_TASK);
    check(forward(&ctx, &key) == &key && seen_window == WINDOW &&
          seen_base_x == 735 && seen_base_y == -3 && seen_win_x == -11 && seen_win_y == 29 &&
          seen_scr_x == 701 && seen_scr_y == -30,
          "callback observes live IntuitionBase, Window and Screen mouse fields and a mapped active window");
    check((WORD)m68k_read16(&ctx, OTHER_WINDOW + 14) == -11 &&
          (WORD)m68k_read16(&ctx, OTHER_SCREEN + 16) == -30,
          "generated aliases receive the same mouse updates as the manual shadows");

    set_active_window(&ibase, &unknown);
    ibase.MouseX = -91;
    scr.MouseY = 41;
    win.MouseY = 500;
    check(forward(&ctx, &key) == &key && seen_window == 0 && seen_base_x == -91 && seen_scr_y == 41 &&
          seen_win_y == 29 && ctx.num_shadows == 6 && guest_blocks == 1,
          "an active native window without a Window shadow clears ActiveWindow without creating a shadow");
    set_active_window(&ibase, NULL);
    ibase.ActiveScreen = NULL;
    check(forward(&ctx, &key) == &key && seen_window == 0 && seen_scr_y == 41,
          "no active window or screen leaves old object shadows alone");
    ctx.shadow_map[0].m68k_addr = GUEST_TASK;
    ctx.shadow_map[0].native_ptr = &app;
    ctx.shadow_map[0].type = TASK_TYPE;
    ctx.shadow_map[0].exec_task = 0;
    ctx.num_shadows = 1;

    mode = REWRITE;
    out = forward(&ctx, &key);
    check(out && out != &key && out != &mouse && out->ie_NextEvent == &mouse &&
          out->ie_Code == 0x2b && out->ie_Prev1DownCode == 0x55 && out->ie_Prev2DownQual == 0x88,
          "remove original head and prepend an owned native copy of a guest-allocated event");
    check(mouse.ie_Class == IECLASS_POINTERPOS && mouse.ie_SubClass == 2 &&
          mouse.ie_Code == 0x77 && mouse.ie_Qualifier == 0x22 && mouse.ie_X == 123 && mouse.ie_Y == -456 &&
          mouse.ie_TimeStamp.tv_secs == 14 && mouse.ie_TimeStamp.tv_micro == 27 && !mouse.ie_NextEvent,
          "native successor gets all modified fields and the terminating link");
    check(app.tc_SigRecvd == (1U << 17), "Exec Signal reaches the guest task");
    ctx.num_shadows = 0;
    mem[INSERT + 7] = 0;
    check(out && out->ie_Code == 0x2b, "inserted native event survives changes to the guest allocation");

    mode = BAD_CHAIN;
    check(forward(&ctx, &key) == &key && key.ie_Code == 0x34 && key.ie_NextEvent == &mouse,
          "malformed result leaves the chain untouched");
    mode = CYCLE;
    check(forward(&ctx, &key) == &key && key.ie_NextEvent == &mouse, "cyclic result passes the original chain");
    before = guest_calls;
    ctx.faulted = TRUE;
    check(forward(&ctx, &key) == &key && guest_calls == before, "faulted program passes original chain");
    ctx.faulted = FALSE;
    ctx.running = FALSE;
    check(forward(&ctx, &key) == &key && guest_calls == before, "stopped root program passes original chain");
    ctx.running = TRUE;
    mode = EAT;
    check(forward(&ctx, &key) == NULL, "D0 zero consumes the entire chain");

    tablet.ient_TabletX = 12345;
    tablet.ient_RangeX = 40000;
    tablet.ient_RangeY = 50000;
    tablet.ient_TagList = tags;
    tablet.ient_CallBack = tablet_hook;
    mode = PAYLOAD;
    mouse.ie_Class = IECLASS_NEWPOINTERPOS;
    mouse.ie_SubClass = IESUBCLASS_NEWTABLET;
    mouse.ie_EventAddress = &tablet;
    out = forward(&ctx, &mouse);
    check(out == &mouse && mouse.ie_Class == IECLASS_NEWPOINTERPOS &&
          mouse.ie_SubClass == IESUBCLASS_NEWTABLET && mouse.ie_EventAddress == &tablet,
          "a tablet event keeps the payload address its owner gave it");
    check(tablet.ient_TabletX == 4321 && tablet.ient_RangeX == 40000 && tablet.ient_RangeY == 50000 &&
          tablet.ient_TagList == tags && tablet.ient_CallBack == tablet_hook,
          "tablet modifications reach the native payload while its hook and tags stay attached");

    struct IEPointerPixel pixel = { .iepp_Screen = &scr, .iepp_Position = { 12, 34 } };
    mode = IDENTITY;
    mouse.ie_SubClass = IESUBCLASS_PIXEL;
    mouse.ie_EventAddress = &pixel;
    out = forward(&ctx, &mouse);
    check(out == &mouse && mouse.ie_EventAddress == &pixel && pixel.iepp_Screen == &scr &&
          pixel.iepp_Position.X == 12 && pixel.iepp_Position.Y == 34,
          "a pixel event keeps its payload address and screen");

    struct IEPointerTablet old_tablet = { .iept_Range = { 640, 480 }, .iept_Value = { 320, 240 }, .iept_Pressure = -5 };
    mouse.ie_SubClass = IESUBCLASS_TABLET;
    mouse.ie_EventAddress = &old_tablet;
    out = forward(&ctx, &mouse);
    check(out == &mouse && mouse.ie_EventAddress == &old_tablet && old_tablet.iept_Range.X == 640 &&
          old_tablet.iept_Value.Y == 240 && old_tablet.iept_Pressure == -5,
          "an old tablet event keeps its payload address and values");

    tablet.ient_TabletX = 12345;
    mouse.ie_SubClass = IESUBCLASS_NEWTABLET;
    mouse.ie_EventAddress = &tablet;
    mode = PAYLOAD_TO_MOUSE;
    out = forward(&ctx, &mouse);
    check(out && out != &mouse && out->ie_Class == IECLASS_RAWMOUSE && out->ie_X == 31 && out->ie_Y == 47 &&
          !out->ie_NextEvent,
          "a tablet event turned into a mouse event is delivered as a copy");
    check(mouse.ie_Class == IECLASS_NEWPOINTERPOS && mouse.ie_SubClass == IESUBCLASS_NEWTABLET &&
          mouse.ie_EventAddress == &tablet && tablet.ient_TabletX == 12345 && tablet.ient_TagList == tags,
          "the native tablet event and its payload stay as their owner left them");

    mode = PAYLOAD_DROP;
    out = forward(&ctx, &mouse);
    check(out && out != &mouse && out->ie_Class == IECLASS_NEWPOINTERPOS && !out->ie_EventAddress &&
          mouse.ie_EventAddress == &tablet,
          "a tablet event whose payload the handler dropped is delivered as a copy");

    mode = MOUSE_TO_PAYLOAD;
    mouse.ie_Class = IECLASS_RAWMOUSE;
    mouse.ie_SubClass = 0;
    mouse.ie_X = 5;
    mouse.ie_Y = 6;
    out = forward(&ctx, &mouse);
    const struct IENewTablet *made = out ? out->ie_EventAddress : NULL;
    check(out && out != &mouse && out->ie_Class == IECLASS_NEWPOINTERPOS &&
          out->ie_SubClass == IESUBCLASS_NEWTABLET && made && made->ient_TabletX == 77 &&
          made->ient_RangeX == 1000 && made->ient_RangeY == 2000,
          "a mouse event turned into a tablet event is delivered as a copy with its own payload");
    check(mouse.ie_Class == IECLASS_RAWMOUSE && mouse.ie_X == 5 && mouse.ie_Y == 6,
          "the native mouse event never receives a payload address");

    mode = TIMEOUT;
    before = guest_calls;
    check(forward(&ctx, &key) == &key && key.ie_Code == 0x34 && guest_calls == before + 1,
          "an incomplete invocation keeps the native chain");
    mode = IDENTITY;
    check(forward(&ctx, &key) == &key && guest_calls == before + 2, "the next invocation can still complete");

    current = &child;
    m68k_gil_obtain(&ctx);
    cpu.a[1] = OTHER_REQUEST;
    m68k_write16(&ctx, OTHER_REQUEST + IO_COMMAND, IND_ADDHANDLER);
    m68k_write32(&ctx, OTHER_REQUEST + IO_DATA, SECOND);
    control_peer = wait_during_control;
    m68k_SendIO(&ctx, &cpu);
    check(!control_peer && !ctx.ioreqs[1].waiting && !ctx.ioreqs[1].waiters,
          "the control and the early WaitIO released their holds");
    check(handler_count == 2 && handlers[0]->is_Node.ln_Pri == 20 && handlers[1]->is_Node.ln_Pri == -15,
          "native device sees both priorities and runs the higher one first");
    check(ctx.ioreqs[1].queued && !IsMsgPortEmpty(&port) &&
          m68k_CheckIO(&ctx, &cpu) == OTHER_REQUEST && ctx.ioreqs[1].queued,
          "CheckIO leaves the posted handler reply for collection");
    check(m68k_WaitIO(&ctx, &cpu) == 0 && !ctx.ioreqs[1].waiters &&
          !ctx.ioreqs[1].queued && IsMsgPortEmpty(&port),
          "WaitIO collects the handler reply and clears queued");

    check_key_conversion(&ctx);

    mode = IDENTITY;
    ctx.running = FALSE;
    before = guest_calls;
    m68k_gil_release(&ctx);
    check(forward(&ctx, &key) == &key && guest_calls == before + 1,
          "a running child still receives events after the root stops");
    m68k_gil_obtain(&ctx);
    m68k_input_task_end(&ctx);
    check(handler_count == 1, "child exit removes its handler and preserves the root handler");
    m68k_gil_release(&ctx);

    current = &app;
    m68k_gil_obtain(&ctx);
    ctx.running = TRUE;
    dispatch_before_control = TRUE;
    before = guest_calls;
    check(control(&ctx, &cpu, IND_REMHANDLER, FIRST) == 0 && handler_count == 0,
          "explicit remove can use a different input.device request");
    dispatch_before_control = FALSE;
    check(guest_calls == before + 1 && ctx.gil.owner == &app,
          "a callback ahead of native removal runs before the command replies and the guest regains the GIL");
    cpu.a[1] = REQUEST;
    m68k_write16(&ctx, REQUEST + IO_COMMAND, IND_ADDHANDLER);
    m68k_write32(&ctx, REQUEST + IO_DATA, FIRST);
    mem[REQUEST + IO_FLAGS] = IOF_QUICK;
    dev_BeginIO(&ctx, &cpu);
    check(handler_count == 1 && !ctx.ioreqs[0].queued && IsMsgPortEmpty(&port),
          "quick BeginIO registers and completes without a reply");

    m68k_write32(&ctx, REQUEST + IO_DATA, SECOND);
    m68k_SendIO(&ctx, &cpu);
    reply = GetMsg(&port);
    check(reply && m68k_ioreq_getmsg(&ctx, reply) == REQUEST && !ctx.ioreqs[0].queued,
          "GetMsg collects the handler command reply and clears queued");
    ReplyMsg(&second_reply);
    m68k_CloseDevice(&ctx, &cpu);
    check(handler_count == 0 && closes == 1, "CloseDevice withdraws its handlers before closing");
    check(GetMsg(&port) == &second_reply, "CloseDevice preserves the next reply after GetMsg");

    open_request(&ctx, REQUEST, 0, &port);
    m68k_write16(&ctx, REQUEST + IO_COMMAND, IND_REMHANDLER);
    m68k_SendIO(&ctx, &cpu);
    check((BYTE)mem[REQUEST + IO_ERROR] == IOERR_BADADDRESS && ctx.ioreqs[0].queued &&
          port.mp_MsgList.lh_Head == &ctx.ioreqs[0].native->io_Message.mn_Node,
          "a failed handler command also posts a reply");
    ReplyMsg(&second_reply);
    m68k_CloseDevice(&ctx, &cpu);
    check(closes == 2 && !ctx.ioreqs[0].native && mem[REQUEST + IO_MSGTYPE] == NT_FREEMSG &&
          port.mp_MsgList.lh_Head == &second_reply.mn_Node &&
          GetMsg(&port) == &second_reply && IsMsgPortEmpty(&port),
          "close collects the outstanding handler reply and preserves the next message");

    /* Supply a bound copy to the real handler and close paths. */
    open_request(&ctx, REQUEST, 0, &port);
    ctx.ioreqs[0].copy_owner = &ctx.ioreqs[1];
    cpu.a[1] = REQUEST;
    m68k_write16(&ctx, REQUEST + IO_COMMAND, IND_ADDHANDLER);
    m68k_write32(&ctx, REQUEST + IO_DATA, FIRST);
    m68k_SendIO(&ctx, &cpu);
    check(handler_count == 1 && ctx.input_handlers && ctx.input_handlers->open == &ctx.ioreqs[1] &&
          !ctx.ioreqs[0].waiting && !ctx.ioreqs[0].refused && ctx.ioreqs[0].queued &&
          !((struct IOStdReq *)ctx.ioreqs[0].native)->io_Data &&
          port.mp_MsgList.lh_Head == &ctx.ioreqs[0].native->io_Message.mn_Node,
          "the copy owns the reply and the open owns the input handler");
    open_request(&ctx, OTHER_REQUEST + 0x100, 2, &port);
    cpu.a[1] = OTHER_REQUEST;
    m68k_CloseDevice(&ctx, &cpu);
    check(handler_count == 1 && closes == 3 && !ctx.ioreqs[1].native &&
          ctx.input_handlers && ctx.input_handlers->open == &ctx.ioreqs[2] &&
          ctx.ioreqs[0].copy_owner == &ctx.ioreqs[2] && ctx.ioreqs[0].queued,
          "the copy and its installed handler survive an equal open's close");
    cpu.a[1] = OTHER_REQUEST + 0x100;
    m68k_CloseDevice(&ctx, &cpu);
    check(!handler_count && closes == 4 && !ctx.ioreqs[0].native && !ctx.ioreqs[2].native &&
          IsMsgPortEmpty(&port), "last close collects the copy and removes its handler once");
    cpu.a[1] = OTHER_REQUEST;
    open_request(&ctx, OTHER_REQUEST, 1, &port);
    check(control(&ctx, &cpu, IND_ADDHANDLER, SECOND) == 0 && handler_count == 1,
          "second open still supports registering a handler");
    m68k_gil_release(&ctx);
    m68k_input_cleanup(&ctx);
    check(handler_count == 0 && additions == removals && !guest_blocks && !timer_opens && !prepared,
          "context exit withdraws the last handler and frees its guest storage and CPU");
    check(!controls_with_gil, "native add and remove I/O run with the guest GIL released");
    check_reused_task_handler(&ctx, &cpu);

finish:
    for (unsigned i = 0; i < 2; ++i)
        if (ctx.ioreqs[i].native)
        {
            cpu.a[1] = ctx.ioreqs[i].m68k;
            m68k_CloseDevice(&ctx, &cpu);
        }
    check(native_blocks == 0, "no native allocations remain");
    printf("%u/%u input handler checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
