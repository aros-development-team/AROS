/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Run 68k child code on Moira with a deterministic E-clock and native Wait.
*/
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#include "test_child_irq_native.h"
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/tasks.h>
#include <hardware/cia.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <vector>

#define M68KEMU_HOST_WITH_MOIRA
#define M68KEMU_HOST_CUSTOM_IO
#define M68KEMU_HOST_CUSTOM_PORT_TWINS
#define M68KEMU_HOST_CUSTOM_TASK_STATE
#define M68KEMU_HOST_CUSTOM_TASK_REMOVED
#include "m68kemu_host_stubs.inc"
#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"
#include "timer_layout.inc"

extern "C" {
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }
}

static constexpr ULONG APP_SIG = 1u << 16;
static constexpr ULONG WAIT_SIGS = APP_SIG | SIGF_M68KEMU;
static constexpr ULONG COUNTER = 0x3000, SERVER = 0x3200, HANDLER = 0x3400;
static constexpr ULONG CHILD = 0x4000, SYS_BASE = 0x5000, CHILD_STACK = 0xF000;
static constexpr ULONG CIA_SERVER = 0x3500, CONSOLE_NAME = 0x3600, CONSOLE_IO = 0x3700;
static constexpr ULONG CONSOLE_REPLY_PORT = CONSOLE_IO + 14;
static constexpr ULONG CLOCK_START = 1000, VBL_US = 20000;
static constexpr ULONG ARM_AT = CLOCK_START + 5000;
static constexpr ULONG CIA_LATCH = 1000, CIA_PAL_HZ = 709379;
static constexpr ULONG CIA_US = ((CIA_LATCH + 1) * 1000000 + CIA_PAL_HZ - 1) / CIA_PAL_HZ;
static struct Task parent_storage, child_storage;
static auto *const parent_task = &parent_storage;
static auto *const child_task = &child_storage;

enum class ArmInWait { none, vblank, intena, cia, earlier_cia };

enum class TimerCase { none, single, shared, abort, ignored, foreign };
static constexpr ULONG TIMER_IO = 0x3800;
static constexpr ULONG REPLY_SIG = 1u << 17;
static constexpr ULONG TIMER_US = 3 * VBL_US + 5000;

struct PendingTimer
{
    struct IORequest *io;
    ULONG at;
};

struct TestHost
{
    M68KEmuContext *ctx = nullptr;
    ULONG now = CLOCK_START, read_step = 0;
    ULONG app_signal_at = CLOCK_START + 45000;
    struct M68KTaskState *child = nullptr;
    std::vector<PendingTimer> timers;
    TimerCase timer_case = TimerCase::none;
    struct IORequest *program = nullptr;
    struct Message other = {};
    unsigned submissions = 0, collections = 0;
    bool returned = false, synchronous = false;
    unsigned begins = 0;
    struct IORequest *console = nullptr, *console_pending = nullptr;
    unsigned console_opens = 0, console_closes = 0, console_sleeps = 0;
    bool console_signalless = false;
    void *waiting_cpu = nullptr;
    unsigned waits = 0, timer_wakes = 0;
    unsigned max_waits = 12;
    unsigned delay_double_submits = 0;
    unsigned ioreq_allocs = 0, ioreq_frees = 0;
    unsigned native_delays = 0;
    bool fail_next_ioreq = false;
    ArmInWait arm_in_wait = ArmInWait::none;
    unsigned arm_signals = 0;
    bool context_ok = true;
    std::vector<ULONG> irq_times;
    std::vector<UWORD> irq_levels;
};
static TestHost host;

/* The native task has precisely the 16 Exec user signal bits. */
BYTE AllocSignal(LONG requested)
{
    auto &alloc = FindTask(NULL)->tc_SigAlloc;
    for (unsigned bit = 16; bit < 32; ++bit)
    {
        ULONG mask = 1u << bit;
        if ((requested == -1 || requested == static_cast<LONG>(bit)) && !(alloc & mask))
        {
            alloc |= mask;
            return bit;
        }
    }
    return -1;
}

struct MsgPort *CreateMsgPort()
{
    auto *port = static_cast<struct MsgPort *>(calloc(1, sizeof(struct MsgPort)));
    if (port)
    {
        BYTE bit = AllocSignal(-1);
        if (bit < 0)
        {
            free(port);
            return nullptr;
        }
        port->mp_Node.ln_Type = NT_MSGPORT;
        port->mp_Flags = PA_SIGNAL;
        port->mp_SigBit = bit;
        port->mp_SigTask = FindTask(NULL);
        NEWLIST(&port->mp_MsgList);
    }
    return port;
}

void DeleteMsgPort(struct MsgPort *port)
{
    static_cast<struct Task *>(port->mp_SigTask)->tc_SigAlloc &= ~(1u << port->mp_SigBit);
    free(port);
}

struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size)
{
    if (host.fail_next_ioreq)
    {
        host.fail_next_ioreq = false;
        return nullptr;
    }
    auto *io = static_cast<struct IORequest *>(calloc(1, size));
    if (io)
    {
        io->io_Message.mn_ReplyPort = port;
        ++host.ioreq_allocs;
    }
    return io;
}

void DeleteIORequest(struct IORequest *io)
{
    if (io)
        ++host.ioreq_frees;
    free(io);
}

LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG)
{
    static struct Device timer_device, console_device;
    if (!strcmp(name, "timer.device"))
    {
        io->io_Device = &timer_device;
        return 0;
    }
    if (!strcmp(name, "console.device") && unit == static_cast<ULONG>(-1))
    {
        auto *port = io->io_Message.mn_ReplyPort;
        assert(port && port->mp_Flags == PA_SIGNAL && port->mp_SigTask == child_task);
        io->io_Device = &console_device;
        host.console = io;
        ++host.console_opens;
        return 0;
    }
    return -1;
}

void CloseDevice(struct IORequest *io)
{
    if (io == host.console)
    {
        auto *port = io->io_Message.mn_ReplyPort;
        host.console_signalless = port->mp_Flags == PA_IGNORE && !port->mp_SigTask;
        assert(!host.console_pending);
        ++host.console_closes;
        host.console = nullptr;
    }
}
static bool timer_is_pending(struct IORequest *io)
{
    for (const auto &entry : host.timers)
        if (entry.io == io)
            return true;
    return false;
}

struct IORequest *CheckIO(struct IORequest *io)
{
    return timer_is_pending(io) || io == host.console_pending ? nullptr : io;
}

static void enqueue_reply(struct List &list, struct Node &node)
{
    node.ln_Pred = list.lh_TailPred;
    node.ln_Succ = reinterpret_cast<struct Node *>(&list.lh_Tail);
    list.lh_TailPred->ln_Succ = &node;
    list.lh_TailPred = &node;
}

static void timer_reply(struct IORequest *io)
{
    io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    if (io != host.program)
        return;

    auto &list = io->io_Message.mn_ReplyPort->mp_MsgList;
    if (host.timer_case == TimerCase::shared && host.submissions)
        enqueue_reply(list, host.other.mn_Node);
    enqueue_reply(list, io->io_Message.mn_Node);
    reinterpret_cast<struct timerequest *>(io)->tr_time = {};
}

static ULONG deliver_timers()
{
    ULONG mask = 0;
    for (auto it = host.timers.begin(); it != host.timers.end();)
    {
        if (it->at > host.now)
        {
            ++it;
            continue;
        }
        auto *port = it->io->io_Message.mn_ReplyPort;
        if (port->mp_Flags == PA_SIGNAL && port->mp_SigTask == child_task)
            mask |= 1u << port->mp_SigBit;
        timer_reply(it->io);
        it = host.timers.erase(it);
    }
    return mask;
}

void AbortIO(struct IORequest *io)
{
    for (auto it = host.timers.begin(); it != host.timers.end(); ++it)
        if (it->io == io)
        {
            host.timers.erase(it);
            if (io == host.program)
            {
                io->io_Error = IOERR_ABORTED;
                child_task->tc_SigRecvd |= REPLY_SIG;
            }
            timer_reply(io);
            return;
        }
}

LONG WaitIO(struct IORequest *io)
{
    if (io == host.program && host.synchronous)
        assert(!(io->io_Flags & IOF_QUICK));
    if (io == host.program && !CheckIO(io))
    {
        /* Native blocking collection advances time without running a server. */
        assert(host.timers.size() == 1 && host.timers.front().io == io);
        host.now = host.timers.front().at;
        child_task->tc_SigRecvd &= ~deliver_timers();
    }
    if (io == host.program && io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
    {
        auto &node = io->io_Message.mn_Node;
        assert(node.ln_Succ && node.ln_Pred);
        node.ln_Pred->ln_Succ = node.ln_Succ;
        node.ln_Succ->ln_Pred = node.ln_Pred;
        node.ln_Succ = node.ln_Pred = nullptr;
        ++host.collections;
    }
    assert(CheckIO(io));
    if (io == host.console)
        assert(io->io_Message.mn_ReplyPort->mp_Flags == PA_IGNORE);
    return io->io_Error;
}
LONG DoIO(struct IORequest *io)
{
    if (io == host.program)
    {
        io->io_Flags = IOF_QUICK;
        io->io_Message.mn_Node.ln_Type = 0;
        BeginIO(io);
        return (io->io_Flags & IOF_QUICK) ? io->io_Error : WaitIO(io);
    }
    auto *port = io->io_Message.mn_ReplyPort;
    assert(io == host.console && port->mp_Flags == PA_SIGNAL && port->mp_SigTask == FindTask(NULL));
    io->io_Error = 0;
    return io->io_Error;
}
struct Message *GetMsg(struct MsgPort *) { return nullptr; }

void BeginIO(struct IORequest *io)
{
    if (io == host.console)
    {
        DoIO(io);
        return;
    }
    assert(host.synchronous && io == host.program && host.ctx->ioreqs[0].waiting);
    assert(io->io_Flags == IOF_QUICK && !io->io_Message.mn_Node.ln_Type);
    ++host.begins;
    if (io->io_Command == CMD_INVALID)
    {
        io->io_Error = IOERR_NOCMD;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        return;
    }
    SendIO(io);
}

void SendIO(struct IORequest *io)
{
    if (io == host.console)
    {
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        auto *port = io->io_Message.mn_ReplyPort;
        assert(port->mp_Flags == PA_IGNORE && !port->mp_SigTask && !host.console_pending);
        host.console_pending = io;
        return;
    }
    if (io == host.program)
    {
        ++host.submissions;
        io->io_Flags = 0;
        io->io_Error = 0;
        io->io_Message.mn_Node.ln_Type = 0;
    }
    assert(io->io_Command == TR_ADDREQUEST);
    auto *req = reinterpret_cast<struct timerequest *>(io);
    ULONG deadline = host.now + req->tr_time.tv_secs * 1000000 + req->tr_time.tv_micro;
    assert(deadline > host.now);
    if (timer_is_pending(io) || io->io_Message.mn_Node.ln_Type == NT_MESSAGE ||
        io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
    {
        ++host.delay_double_submits;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        for (auto &entry : host.timers)
            if (entry.io == io)
            {
                entry.at = deadline;
                return;
            }
        host.timers.push_back({io, deadline});
        return;
    }
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    host.timers.push_back({io, deadline});
}

ULONG m68kemu_host_read_eclock(struct Device *, struct EClockVal *value)
{
    value->ev_hi = 0;
    value->ev_lo = host.now;
    host.now += host.read_step;
    return 1000000;
}

void Signal(struct Task *task, ULONG sigs)
{
    assert(host.ctx->gil.owner == parent_task && task == child_task && sigs == SIGF_M68KEMU);
    ++host.arm_signals;
    task->tc_SigRecvd |= sigs;
}

ULONG SetSignal(ULONG signals, ULONG mask)
{
    auto &received = FindTask(NULL)->tc_SigRecvd;
    ULONG old = received;
    received = (old & ~mask) | (signals & mask);
    return old;
}

static void start_cia_timer(M68KEmuContext *ctx)
{
    m68k_chipset_write8(ctx, 0xBFEE01, 0x10 | CIACRAF_START | CIACRAF_RUNMODE, CHILD);
    assert(ctx->chipset.cia[0].timer[0].counter == CIA_LATCH);
    assert(ctx->chipset.cia[0].timer[0].control & CIACRAF_START);
}

/* Run task B after task A drops the GIL, before the kernel consumes signals. */
static void arm_while_waiting()
{
    assert(FindTask(NULL) == child_task);
    assert(!host.timers.empty() == (host.arm_in_wait == ArmInWait::earlier_cia));
    host.now = ARM_AT;
    m68kemu_host_task = parent_task;
    m68k_gil_obtain(host.ctx);
    switch (host.arm_in_wait)
    {
        case ArmInWait::vblank:
            m68k_chipset_add_int_server(host.ctx, INTB_VERTB, SERVER);
            m68k_chipset_add_int_server(host.ctx, INTB_VERTB, SERVER);
            break;
        case ArmInWait::intena:
            m68k_chipset_write16(host.ctx, 0x09A, INTF_SETCLR | INTF_VERTB);
            m68k_chipset_write16(host.ctx, 0x09A, INTF_SETCLR | INTF_VERTB);
            break;
        case ArmInWait::cia:
            start_cia_timer(host.ctx);
            break;
        case ArmInWait::earlier_cia:
            start_cia_timer(host.ctx);
            m68k_chipset_write8(host.ctx, 0xBFEE01, 0, CHILD);
            start_cia_timer(host.ctx);
            break;
        case ArmInWait::none:
            std::abort();
    }
    m68k_gil_release(host.ctx);
    m68kemu_host_task = child_task;
}

ULONG Wait(ULONG sigs)
{
    ++host.waits;
    assert(host.waits <= host.max_waits && !host.ctx->gil.owner);
    host.waiting_cpu = host.child->cur_cpu;
    if (host.program)
    {
        bool poll = host.timer_case == TimerCase::ignored || host.timer_case == TimerCase::foreign;
        assert(sigs == (SIGF_M68KEMU | ((poll) ? 0 : REPLY_SIG)));
    }
    if (host.waits == 1 && host.arm_in_wait != ArmInWait::none)
        arm_while_waiting();
    ULONG pending = child_task->tc_SigRecvd & sigs;
    if (pending)
    {
        child_task->tc_SigRecvd &= ~pending;
        return pending;
    }
    while (!host.timers.empty())
    {
        ULONG earliest = host.timers.front().at;
        for (const auto &entry : host.timers)
            if (entry.at < earliest)
                earliest = entry.at;
        if ((sigs & APP_SIG) && earliest >= host.app_signal_at)
            break;
        host.now = earliest;
        ULONG mask = deliver_timers();
        assert(!(mask & ~sigs));
        if (mask)
        {
            host.timer_wakes++;
            return mask;
        }
    }
    assert(sigs & APP_SIG);
    host.now = host.app_signal_at;
    /* Model a private wake pending when the guest signal arrives. */
    return sigs & WAIT_SIGS;
}

void Delay(ULONG ticks)
{
    assert(!host.ctx->gil.owner);
    if (host.console_pending)
    {
        assert(ticks == 1);
        host.console_pending->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        host.console_pending = nullptr;
        ++host.console_sleeps;
        return;
    }
    ++host.native_delays;
    host.now += ticks * 20000;
    if (host.program)
        child_task->tc_SigRecvd |= deliver_timers();
}

static IPTR clear_blitter_busy(M68KEmuContext *ctx, void *)
{
    ctx->chipset.blitter.busy = FALSE;
    return 0;
}

static IPTR arm_oom_ioreq(M68KEmuContext *, void *)
{
    host.fail_next_ioreq = true;
    return 0;
}

static IPTR fault_program(M68KEmuContext *ctx, void *)
{
    m68k_program_stop(ctx, TRUE);
    return 0;
}

static IPTR probe_irq(M68KEmuContext *ctx, void *cpu)
{
    UWORD sr = M68KEmu_GetSR(cpu);
    unsigned level = (sr >> 8) & 7;
    unsigned depth = host.waiting_cpu ? 1 : 0;
    if (host.program)
    {
        assert(!host.returned && !host.collections && host.child->cur_cpu == cpu);
        M68KEmu_SetA(cpu, 1, TIMER_IO);
        m68k_SendIO(ctx, cpu);
        assert(host.submissions == 1);
        const LONG nested = static_cast<LONG>(m68k_WaitIO(ctx, cpu));
        assert(nested == IOERR_NOCMD);
        if (host.timer_case == TimerCase::abort)
            m68k_AbortIO(ctx, cpu);
    }
    host.irq_times.push_back(host.now);
    host.irq_levels.push_back(level);
    host.context_ok &= (sr & 0x2000) && (ctx->chipset.irq_active & (1u << level)) &&
        ctx->gil.owner == child_task && host.child->cur_cpu == cpu &&
        host.child->task == child_task && host.child->nest_depth == depth &&
        cpu != host.waiting_cpu && !ctx->running;
    return 0;
}

static void immediate_waits(M68KEmuContext *ctx, void *cpu)
{
    auto *io = host.program;
    auto &slot = ctx->ioreqs[0];
    slot.pending = slot.queued = TRUE;
    slot.submitter = child_task;
    io->io_Flags = IOF_QUICK;
    io->io_Error = IOERR_NOCMD;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    const LONG quick = static_cast<LONG>(m68k_WaitIO(ctx, cpu));
    assert(quick == IOERR_NOCMD);
    assert(ctx->mem[TIMER_IO + IO_FLAGS] == IOF_QUICK && !host.collections);
    assert(!slot.pending && !slot.queued && !slot.submitter);

    slot.pending = slot.queued = TRUE;
    slot.submitter = child_task;
    io->io_Flags = 0;
    timer_reply(io);
    child_task->tc_SigRecvd |= REPLY_SIG;
    const LONG completed = static_cast<LONG>(m68k_WaitIO(ctx, cpu));
    assert(completed == IOERR_NOCMD);
    assert(!slot.pending && !slot.queued && !slot.submitter);
    assert(host.collections == 1 && (child_task->tc_SigRecvd & REPLY_SIG));
    assert(!host.waits && host.irq_times.empty() && host.now == CLOCK_START);
    child_task->tc_SigRecvd &= ~REPLY_SIG;
    host.collections = 0;
}

static IPTR timer_call(M68KEmuContext *ctx, void *cpu)
{
    if (host.synchronous)
    {
        m68k_write16(ctx, TIMER_IO + IO_COMMAND, CMD_INVALID);
        ctx->mem[TIMER_IO + IO_FLAGS] = 0xff;
        const LONG quick = static_cast<LONG>(m68k_DoIO(ctx, cpu));
        assert(quick == IOERR_NOCMD);
        assert(host.begins == 1 && !host.collections && !host.waits && host.irq_times.empty());
        assert(ctx->mem[TIMER_IO + IO_FLAGS] == IOF_QUICK && !ctx->ioreqs[0].waiting);
        assert(ctx->mem[TIMER_IO + IO_ERROR] == static_cast<UBYTE>(IOERR_NOCMD));
    }
    else
        immediate_waits(ctx, cpu);
    ULONG data[8], address[8];
    for (int n = 0; n < 8; ++n)
    {
        data[n] = M68KEmu_GetD(cpu, n);
        address[n] = M68KEmu_GetA(cpu, n);
    }
    UWORD sr = M68KEmu_GetSR(cpu);
    m68k_write16(ctx, TIMER_IO + IO_COMMAND, TR_ADDREQUEST);
    m68k_write32(ctx, TIMER_IO + IO_LENGTH, TIMER_US);
    if (host.timer_case == TimerCase::single)
        child_task->tc_SigRecvd |= REPLY_SIG;  /* Stale wake with no reply. */
    if (!host.synchronous)
        m68k_SendIO(ctx, cpu);
    IPTR result = (host.synchronous) ? m68k_DoIO(ctx, cpu) : m68k_WaitIO(ctx, cpu);
    assert(host.begins == ((host.synchronous) ? 2u : 0u));
    host.returned = true;
    assert(host.program->io_Message.mn_Node.ln_Type == NT_REPLYMSG &&
           "a collected timer node keeps its reply type");
    for (int n = 0; n < 8; ++n)
    {
        assert(data[n] == M68KEmu_GetD(cpu, n));
        assert(address[n] == M68KEmu_GetA(cpu, n));
    }
    assert(sr == M68KEmu_GetSR(cpu));
    return result;
}

const struct M68KThunkEntry m68kemu_thunks_exec[] = {
    {6, probe_irq}, {12, clear_blitter_busy}, {18, arm_oom_ioreq}, {24, fault_program},
    {30, timer_call}, {318, child_irq_wait_thunk}, {444, m68k_OpenDevice},
    {450, m68k_CloseDevice}, {456, m68k_DoIO}, {462, m68k_SendIO}, {474, m68k_WaitIO}
};
const ULONG m68kemu_thunks_exec_count = sizeof(m68kemu_thunks_exec) / sizeof(*m68kemu_thunks_exec);
const struct M68KThunkEntry m68kemu_thunks_dos[] = {
    {198, child_irq_delay_thunk}
};
const ULONG m68kemu_thunks_dos_count = sizeof(m68kemu_thunks_dos) / sizeof(*m68kemu_thunks_dos);
static const struct M68KThunkEntry child_irq_gfx_thunks[] = {
    {228, child_irq_waitblit_thunk}
};

static void guest_code(M68KEmuContext *ctx, ULONG addr, std::initializer_list<UWORD> words)
{
    for (UWORD op : words)
    {
        m68k_write16(ctx, addr, op);
        addr += 2;
    }
}

static bool timer_deadlines(M68KEmuContext *ctx, TimerCase mode)
{
    bool aborted = mode == TimerCase::abort;
    unsigned periods = (aborted) ? 1 : 3;
    ULONG elapsed = (aborted) ? VBL_US : TIMER_US;
    if (mode == TimerCase::ignored || mode == TimerCase::foreign)
    {
        periods = 4;
        elapsed = periods * VBL_US;
    }
    if (host.irq_times.size() != periods || m68k_read32(ctx, COUNTER) != periods)
        return false;
    for (unsigned i = 0; i < periods; ++i)
        if (host.irq_times[i] != CLOCK_START + (i + 1) * VBL_US || host.irq_levels[i] != 3)
            return false;
    return host.now == CLOCK_START + elapsed;
}

static bool run_timer(M68KEmuContext *ctx, TimerCase mode)
{
    struct MsgPort port = {};
    port.mp_Flags = (mode == TimerCase::ignored) ? PA_IGNORE : PA_SIGNAL;
    port.mp_SigTask = (mode == TimerCase::foreign) ? parent_task : child_task;
    port.mp_SigBit = 17;
    NEWLIST(&port.mp_MsgList);
    struct timerequest req = {};
    host.timer_case = mode;
    host.program = &req.tr_node;
    host.program->io_Message.mn_ReplyPort = &port;
    const LONG open_error = OpenDevice(TIMERNAME, UNIT_MICROHZ, host.program, 0);
    assert(open_error == 0);
    auto &slot = ctx->ioreqs[0];
    slot.native = host.program;
    slot.m68k = TIMER_IO;
    slot.kind = DEV_TIMER;
    ULONG regs[15] = {};
    for (unsigned i = 0; i < 15; ++i)
        regs[i] = 0x12340000 + i;
    regs[9] = TIMER_IO;
    regs[14] = SYS_BASE;
    guest_code(ctx, CHILD, {0x4eae, 0xffe2, 0x4e75});
    m68kemu_host_task = child_task;
    child_task->tc_SigRecvd = APP_SIG;
    m68k_gil_obtain(ctx);
    LONG result = static_cast<LONG>(M68KEmu_RunTask(ctx, CHILD, CHILD_STACK, regs));
    m68k_gil_release(ctx);

    bool aborted = mode == TimerCase::abort;
    LONG error = (aborted) ? IOERR_ABORTED : 0;
    assert(result == error && ctx->mem[TIMER_IO + IO_ERROR] == static_cast<UBYTE>(error));
    assert(!m68k_read32(ctx, TIMER_IO + IO_LENGTH) && !ctx->mem[TIMER_IO + IO_FLAGS]);
    assert(!slot.waiting && !slot.pending && !slot.queued && !slot.submitter);
    assert(host.returned && host.submissions == 1 && host.collections == 1);
    assert(host.context_ok && !host.delay_double_submits && host.timers.empty());
    assert(!ctx->faulted && !ctx->chipset.irq_active && child_task->tc_SigAlloc == 0xffffffffu);
    assert(!host.child->nest_depth && !host.child->cur_cpu && !ctx->chipset_waiters);
    bool shared = mode == TimerCase::shared;
    /* AbortIO replies inside the server, after Wait has consumed its mask. */
    assert(child_task->tc_SigRecvd == (APP_SIG | ((shared || aborted) ? REPLY_SIG : 0)));
    if (shared)
    {
        auto *other = RemHead(&port.mp_MsgList);
        assert(other == &host.other.mn_Node);
    }
    assert(IsListEmpty(&port.mp_MsgList));
    slot = {};
    CloseDevice(host.program);
    host.program = nullptr;
    m68k_ts_timers_free(host.child);
    return timer_deadlines(ctx, mode);
}

static bool test_case(const char *label, unsigned level, bool park, bool saturated = false,
                      ArmInWait arm_in_wait = ArmInWait::none,
                      TimerCase timer = TimerCase::none, bool synchronous = false)
{
    struct M68KEmuLibBase base = {};
    auto ctx = std::unique_ptr<M68KEmuContext, decltype(&M68KEmu_DestroyContext)>(
        M68KEmu_CreateContext(&base), M68KEmu_DestroyContext);
    assert(ctx);
    host = {};
    host.ctx = ctx.get();
    host.arm_in_wait = arm_in_wait;
    parent_task->tc_SigAlloc = child_task->tc_SigAlloc = 0xffff;
    parent_task->tc_SigRecvd = child_task->tc_SigRecvd = 0;
    m68kemu_host_task = parent_task;
    m68k_ts_main(ctx.get());
    m68kemu_host_task = child_task;
    assert(AllocSignal(16) == 16);
    host.child = m68k_ts(ctx.get());
    unsigned guest_signals = 0;
    if (saturated)
        while (AllocSignal(-1) >= 0)
            ++guest_signals;
    ctx->m68k_sysbase = SYS_BASE;
    ctx->num_libs = 1;
    auto &exec = ctx->libs[0];
    strcpy(exec.name, "exec.library");
    exec.jt_start = SYS_BASE - 474;
    exec.m68k_addr = SYS_BASE;
    exec.thunks = m68kemu_thunks_exec;
    exec.num_thunks = m68kemu_thunks_exec_count;
    for (const auto &thunk : m68kemu_thunks_exec)
        guest_code(ctx.get(), SYS_BASE - thunk.lvo, {0xA000});
    m68k_write32(ctx.get(), 0, CHILD_STACK);
    m68k_write32(ctx.get(), 4, SYS_BASE);
    m68k_write32(ctx.get(), 10 * 4, M68KEMU_RTE_ADDR);
    guest_code(ctx.get(), M68KEMU_RTE_ADDR, {0x4E73});
    install_chipset_irq(ctx.get());
    m68k_chipset_start(ctx.get());
    m68k_vbl_due(ctx.get());  /* Establish a common epoch before either task runs. */
    assert(ctx->chipset.vbl_timerio);

    /* ADDQ.L #1,(A1); JSR -6(A6) (probe); MOVEQ #0,D0; RTS */
    guest_code(ctx.get(), HANDLER, {0x5291, 0x4EAE, 0xFFFA, 0x7000, 0x4E75});
    m68k_write32(ctx.get(), SERVER + 14, COUNTER);
    m68k_write32(ctx.get(), SERVER + 18, HANDLER);

    m68kemu_host_task = parent_task;
    m68k_gil_obtain(ctx.get());
    if (level != 2 && arm_in_wait != ArmInWait::vblank)
        m68k_chipset_add_int_server(ctx.get(), INTB_VERTB, SERVER);
    if (arm_in_wait == ArmInWait::intena)
        m68k_chipset_write16(ctx.get(), 0x09A, INTF_VERTB);
    if (level != 3)
    {
        m68k_write32(ctx.get(), CIA_SERVER + 14, COUNTER);
        m68k_write32(ctx.get(), CIA_SERVER + 18, HANDLER);
        m68k_cia_vector(ctx.get(), 0, CIAICRB_TA, CIA_SERVER, TRUE);
        m68k_chipset_write8(ctx.get(), 0xBFE401, CIA_LATCH & 0xFF, CHILD);
        m68k_chipset_write8(ctx.get(), 0xBFE501, CIA_LATCH >> 8, CHILD);
        if (arm_in_wait == ArmInWait::none)
            start_cia_timer(ctx.get());
    }
    m68k_gil_release(ctx.get());

    if (timer != TimerCase::none)
    {
        host.synchronous = synchronous;
        bool ok = run_timer(ctx.get(), timer);
        std::printf("%s %s\n", (ok) ? "PASS" : "FAIL", label);
        return ok;
    }

    if (saturated)
    {
        strcpy(reinterpret_cast<char *>(ctx->mem + CONSOLE_NAME), "console.device");
        /* OpenDevice(console, -1, zeroed IO); Wait(APP_SIG | SIGF_M68KEMU). */
        guest_code(ctx.get(), CHILD, {
            0x207c, 0, CONSOLE_NAME, 0x227c, 0, CONSOLE_IO, 0x70ff, 0x7200,
            0x4eae, 0xfe44, 0x2540, 0x000c,
            0x203c, WAIT_SIGS >> 16, WAIT_SIGS & 0xFFFF, 0x4eae, 0xfec2, 0x2540, 0x0008,
            /* On open success: DoIO, SendIO, WaitIO, CloseDevice. */
            0x4aaa, 0x000c, 0x6618,
            0x227c, 0, CONSOLE_IO, 0x4eae, 0xfe38, 0x4eae, 0xfe32,
            0x4eae, 0xfe26, 0x4eae, 0xfe3e, 0x4e71,
            0x2012, 0x4e75
        });
    }
    else if (park)
    {
        /* Save Wait's return mask and return the IRQ count. */
        guest_code(ctx.get(), CHILD, {0x203c, WAIT_SIGS >> 16, WAIT_SIGS & 0xFFFF, 0x4eae, 0xfec2, 0x2540, 0x0008, 0x2012, 0x4e75});
    }
    else
    {
        /* MOVE.W #16383,D1; DBRA D1,*; MOVE.L D1,8(A2); MOVE.L (A2),D0; RTS */
        guest_code(ctx.get(), CHILD, {0x323C, 0x3FFF, 0x51C9, 0xFFFE, 0x2541, 0x0008, 0x2012, 0x4E75});
        host.read_step = 1000;
        ctx->forbid = 1;   /* HippoPlayer calibrates VBlank under Forbid(). */
    }

    ULONG regs[15] = {};
    regs[10] = COUNTER;  /* A2 */
    regs[14] = SYS_BASE; /* A6 */
    m68kemu_host_task = child_task;
    m68k_gil_obtain(ctx.get());
    ULONG result = M68KEmu_RunTask(ctx.get(), CHILD, CHILD_STACK, regs);
    m68k_gil_release(ctx.get());
    m68k_ts_timers_free(host.child);

    ULONG count = m68k_read32(ctx.get(), COUNTER);
    assert(!ctx->faulted);
    assert(m68k_read32(ctx.get(), COUNTER + 8) == (park ? APP_SIG : 0xFFFF));
    bool ok = count > 0 && result == count && count == host.irq_levels.size() &&
        host.context_ok && !ctx->chipset.irq_active &&
        !host.child->nest_depth && !host.child->cur_cpu;
    if (arm_in_wait != ArmInWait::none)
    {
        bool cia_first = arm_in_wait == ArmInWait::cia || arm_in_wait == ArmInWait::earlier_cia;
        ULONG first = host.irq_times.empty() ? 0 : host.irq_times.front();
        ULONG deadline = ARM_AT + (cia_first ? CIA_US : VBL_US);
        ok &= host.arm_signals == 1 && first >= ARM_AT && first <= deadline &&
            host.irq_levels.front() == (cia_first ? 2 : 3) && host.waits == host.timer_wakes + 2;
        std::printf("  first IRQ at %lu us, deadline %lu us, private wakes %u\n",
                    (unsigned long)first, (unsigned long)deadline, host.arm_signals);
    }
    else if (saturated)
    {
        ok &= guest_signals == 15 && child_task->tc_SigAlloc == 0xffffffffu &&
            m68k_read32(ctx.get(), COUNTER + 12) == 0 &&
            m68k_read32(ctx.get(), CONSOLE_REPLY_PORT) == 0 &&
            host.console_opens == 1 && host.console_closes == 1 && host.console_signalless &&
            host.console_sleeps == 1 && host.timer_wakes == 3 &&
            host.irq_levels == std::vector<UWORD>{2, 3, 3} && host.irq_times.size() == 3 &&
            host.irq_times[0] > CLOCK_START && host.irq_times[0] < CLOCK_START + VBL_US &&
            host.irq_times[1] == CLOCK_START + VBL_US && host.irq_times[2] == CLOCK_START + 2 * VBL_US;
        std::printf("saturated Wait: %u/15 guest signals, %u NULL-port opens, %u async waits\n",
                    guest_signals, host.console_opens, host.console_sleeps);
    }
    else
        for (UWORD actual : host.irq_levels)
            ok &= actual == level;
    if (park && !saturated && arm_in_wait == ArmInWait::none)
        ok &= host.irq_times == std::vector<ULONG>{CLOCK_START + VBL_US, CLOCK_START + 2 * VBL_US} &&
            host.waits == 3 && host.timer_wakes == 2;
    if (level == 2)
        ok &= count == 1;
    std::printf("%s: %s (counter %lu, result %lu, timer wakes %u)\n", ok ? "PASS" : "FAIL",
                label, (unsigned long)count, (unsigned long)result, host.timer_wakes);
    return ok;
}

static bool test_wait_arm()
{
    bool add = test_case("add VBlank server during untimed Wait", 3, true, false, ArmInWait::vblank);
    bool ena = test_case("enable VBlank during untimed Wait", 3, true, false, ArmInWait::intena);
    bool cia = test_case("start CIA-A during untimed Wait", 2, true, false, ArmInWait::cia);
    bool early = test_case("start CIA-A before the scheduled VBlank", 0, true, false, ArmInWait::earlier_cia);
    return add && ena && cia && early;
}

enum class NestedDelayMode { waitblit_outer_short, delay_outer_long, delay_nested_oom, delay_nested_fault };

static bool test_nested_delay_case(const char *label, NestedDelayMode mode)
{
    static constexpr ULONG DOS_BASE = 0x5400, GFX_BASE = 0x5800;
    static constexpr ULONG VBL_FLAG = 0x3020, VBL_AFTER = 0x3024, L6_COUNT = 0x3028;
    static constexpr ULONG VBL_CODE = 0x3240, L6_SERVER = 0x3540, L6_CODE = 0x3580;
    static constexpr UWORD CIAB_LATCH = 14187; /* ~20001 us at 709379 Hz: due at 26001 us from 6000 us */

    struct M68KEmuLibBase base = {};
    auto ctx = std::unique_ptr<M68KEmuContext, decltype(&M68KEmu_DestroyContext)>(
        M68KEmu_CreateContext(&base), M68KEmu_DestroyContext);
    assert(ctx);
    host = {};
    host.ctx = ctx.get();
    host.max_waits = 32;
    parent_task->tc_SigAlloc = child_task->tc_SigAlloc = 0xffff;
    parent_task->tc_SigRecvd = child_task->tc_SigRecvd = 0;
    m68kemu_host_task = parent_task;
    m68k_ts_main(ctx.get());
    m68kemu_host_task = child_task;
    host.child = m68k_ts(ctx.get());

    ctx->m68k_sysbase = SYS_BASE;
    ctx->num_libs = 3;
    auto &exec = ctx->libs[0];
    strcpy(exec.name, "exec.library");
    exec.jt_start = SYS_BASE - 474;
    exec.m68k_addr = SYS_BASE;
    exec.thunks = m68kemu_thunks_exec;
    exec.num_thunks = m68kemu_thunks_exec_count;
    for (const auto &thunk : m68kemu_thunks_exec)
        guest_code(ctx.get(), SYS_BASE - thunk.lvo, {0xA000});

    auto &dos = ctx->libs[1];
    strcpy(dos.name, "dos.library");
    dos.jt_start = DOS_BASE - 198;
    dos.m68k_addr = DOS_BASE;
    dos.thunks = m68kemu_thunks_dos;
    dos.num_thunks = m68kemu_thunks_dos_count;
    guest_code(ctx.get(), DOS_BASE - 198, {0xA000});

    auto &gfx = ctx->libs[2];
    strcpy(gfx.name, "graphics.library");
    gfx.jt_start = GFX_BASE - 228;
    gfx.m68k_addr = GFX_BASE;
    gfx.thunks = child_irq_gfx_thunks;
    gfx.num_thunks = sizeof(child_irq_gfx_thunks) / sizeof(*child_irq_gfx_thunks);
    guest_code(ctx.get(), GFX_BASE - 228, {0xA000});

    m68k_write32(ctx.get(), 0, CHILD_STACK);
    m68k_write32(ctx.get(), 4, SYS_BASE);
    m68k_write32(ctx.get(), 10 * 4, M68KEMU_RTE_ADDR);
    guest_code(ctx.get(), M68KEMU_RTE_ADDR, {0x4E73});
    install_chipset_irq(ctx.get());
    m68k_chipset_start(ctx.get());
    m68k_vbl_due(ctx.get()); /* VBlank epoch at 1000 us -> next VBlank at 21000 us. */
    assert(ctx->chipset.vbl_timerio);
    host.ioreq_allocs = 0;
    host.ioreq_frees = 0;

    /* Advance to 6000 us so next VBlank (21000 us, +15000 us) arrives before
       even a 1-tick outer WaitBlit/Delay (26000 us, +20000 us). */
    host.now = CLOCK_START + 5000;

    m68k_write32(ctx.get(), VBL_FLAG, 1);
    m68k_write32(ctx.get(), VBL_AFTER, 0);
    m68k_write32(ctx.get(), L6_COUNT, 0);

    const UWORD nested_ticks = (mode == NestedDelayMode::waitblit_outer_short ||
                                mode == NestedDelayMode::delay_nested_fault) ? 2 : 1;
    auto emit16 = [&](ULONG &p, UWORD w) { m68k_write16(ctx.get(), p, w); p += 2; };
    auto emit32 = [&](ULONG &p, ULONG v) { emit16(p, UWORD(v >> 16)); emit16(p, UWORD(v)); };

    /* L3 VBlank server: on first firing, optionally arm OOM, call DOS Delay(nested_ticks),
       record VBL_AFTER, optionally clear blitter.busy, return Z=1. */
    {
        ULONG p = VBL_CODE;
        emit16(p, 0x4AB9); emit32(p, VBL_FLAG);      /* TST.L VBL_FLAG */
        ULONG beq_at = p;
        emit16(p, 0x6700);                           /* BEQ.S done */
        emit16(p, 0x42B9); emit32(p, VBL_FLAG);      /* CLR.L VBL_FLAG */
        if (mode == NestedDelayMode::delay_nested_oom)
        {
            emit16(p, 0x2C7C); emit32(p, SYS_BASE);  /* MOVEA.L #SYS_BASE,A6 */
            emit16(p, 0x4EAE); emit16(p, 0xFFEE);    /* JSR -18(A6) [arm_oom_ioreq] */
        }
        emit16(p, 0x7200 | nested_ticks);            /* MOVEQ #nested_ticks,D1 */
        emit16(p, 0x2C7C); emit32(p, DOS_BASE);      /* MOVEA.L #DOS_BASE,A6 */
        emit16(p, 0x4EAE); emit16(p, 0xFF3A);        /* JSR -198(A6) [Delay] */
        emit16(p, 0x52B9); emit32(p, VBL_AFTER);     /* ADDQ.L #1,VBL_AFTER */
        if (mode == NestedDelayMode::waitblit_outer_short)
        {
            emit16(p, 0x2C7C); emit32(p, SYS_BASE);  /* MOVEA.L #SYS_BASE,A6 */
            emit16(p, 0x4EAE); emit16(p, 0xFFF4);    /* JSR -12(A6) [clear_blitter_busy] */
        }
        ULONG done_at = p;
        emit16(p, 0x7000);                           /* MOVEQ #0,D0 (Z=1) */
        emit16(p, 0x4E75);                           /* RTS */
        m68k_write16(ctx.get(), beq_at, UWORD(0x6700u | ((done_at - (beq_at + 2)) & 0xFFu)));
    }
    m68k_write32(ctx.get(), SERVER + 14, COUNTER);
    m68k_write32(ctx.get(), SERVER + 18, VBL_CODE);

    /* L6 CIA-B Timer A server: count firing, and in fault mode jump outside RAM. */
    {
        ULONG p = L6_CODE;
        emit16(p, 0x52B9); emit32(p, L6_COUNT);      /* ADDQ.L #1,L6_COUNT */
        if (mode == NestedDelayMode::delay_nested_fault)
        {
            emit16(p, 0x2C7C); emit32(p, SYS_BASE);  /* MOVEA.L #SYS_BASE,A6 */
            emit16(p, 0x4EAE); emit16(p, 0xFFE8);    /* JSR -24(A6) [fault_program] */
            emit16(p, 0x7000);                       /* MOVEQ #0,D0 */
            emit16(p, 0x4E75);                       /* RTS */
        }
        else
        {
            emit16(p, 0x7000);                       /* MOVEQ #0,D0 */
            emit16(p, 0x4E75);                       /* RTS */
        }
    }
    m68k_write32(ctx.get(), L6_SERVER + 14, L6_COUNT);
    m68k_write32(ctx.get(), L6_SERVER + 18, L6_CODE);

    /* Child task entry: WaitBlit() or Delay(5), then return sentinel. */
    {
        ULONG p = CHILD;
        if (mode == NestedDelayMode::waitblit_outer_short)
        {
            emit16(p, 0x2C7C); emit32(p, GFX_BASE);  /* MOVEA.L #GFX_BASE,A6 */
            emit16(p, 0x4EAE); emit16(p, 0xFF1C);    /* JSR -228(A6) [WaitBlit] */
            emit16(p, 0x7007);                       /* MOVEQ #7,D0 */
            emit16(p, 0x4E75);
        }
        else
        {
            emit16(p, 0x7205);                       /* MOVEQ #5,D1 (100000 us -> 106000 us) */
            emit16(p, 0x2C7C); emit32(p, DOS_BASE);  /* MOVEA.L #DOS_BASE,A6 */
            emit16(p, 0x4EAE); emit16(p, 0xFF3A);    /* JSR -198(A6) [Delay] */
            emit16(p, 0x7009);                       /* MOVEQ #9,D0 */
            emit16(p, 0x4E75);
        }
    }

    m68kemu_host_task = parent_task;
    m68k_gil_obtain(ctx.get());
    m68k_chipset_add_int_server(ctx.get(), INTB_VERTB, SERVER);
    /* Arm L6 CIA-B Timer A one-shot (~20001 us -> fires at 26001 us, keeping
       m68k_chipset_wait_armed() TRUE at IPL 3 when VBlank fires at 21000 us). */
    m68k_cia_vector(ctx.get(), 1, CIAICRB_TA, L6_SERVER, TRUE);
    m68k_chipset_write8(ctx.get(), 0xBFD400, CIAB_LATCH & 0xFF, CHILD);
    m68k_chipset_write8(ctx.get(), 0xBFD500, CIAB_LATCH >> 8, CHILD);
    m68k_chipset_write8(ctx.get(), 0xBFDE00, 0x10 | CIACRAF_START | CIACRAF_RUNMODE, CHILD);
    if (mode == NestedDelayMode::waitblit_outer_short)
        ctx->chipset.blitter.busy = TRUE;
    m68k_gil_release(ctx.get());

    ULONG regs[15] = {};
    regs[14] = SYS_BASE;
    m68kemu_host_task = child_task;
    m68k_gil_obtain(ctx.get());
    ULONG result = M68KEmu_RunTask(ctx.get(), CHILD, CHILD_STACK, regs);
    m68k_gil_release(ctx.get());

    bool no_pending_before_free = host.timers.empty();
    bool delay_reaped_before_free =
        host.child->delay_req && host.child->delay_req->tr_node.io_Message.mn_Node.ln_Type == 0;
    m68k_ts_timers_free(host.child);

    ULONG vbl_after = m68k_read32(ctx.get(), VBL_AFTER);
    ULONG l6_hits = m68k_read32(ctx.get(), L6_COUNT);
    bool ok = host.delay_double_submits == 0 && no_pending_before_free &&
        delay_reaped_before_free && host.timers.empty() &&
        host.ioreq_allocs == host.ioreq_frees &&
        !ctx->chipset.irq_active && !host.child->nest_depth && !host.child->cur_cpu;

    switch (mode)
    {
        case NestedDelayMode::waitblit_outer_short:
            ok &= !ctx->faulted && result == 7 && vbl_after == 1 && l6_hits == 1 &&
                host.now == 61000 && host.ioreq_allocs == 3 && host.native_delays == 0;
            break;
        case NestedDelayMode::delay_outer_long:
            ok &= !ctx->faulted && result == 9 && vbl_after == 1 && l6_hits == 1 &&
                host.now == 106000 && host.ioreq_allocs == 3 && host.native_delays == 0;
            break;
        case NestedDelayMode::delay_nested_oom:
            ok &= !ctx->faulted && result == 9 && vbl_after == 1 && l6_hits == 1 &&
                host.now == 106000 && host.ioreq_allocs == 2 && host.native_delays == 1;
            break;
        case NestedDelayMode::delay_nested_fault:
            ok &= ctx->faulted && vbl_after == 0 && l6_hits == 1 &&
                host.now == 26001 && host.ioreq_allocs == 3 && host.native_delays == 0;
            break;
    }

    std::printf("%s: %s (double_submits %u, now %lu us, vbl_after %lu, l6 %lu, ioreqs %u/%u, pending %zu)\n",
                ok ? "PASS" : "FAIL", label, host.delay_double_submits, (unsigned long)host.now,
                (unsigned long)vbl_after, (unsigned long)l6_hits,
                host.ioreq_allocs, host.ioreq_frees, host.timers.size());
    return ok;
}

static bool test_nested_delay()
{
    bool a = test_nested_delay_case("WaitBlit -> VBlank Delay(2) with L6 CIA (outer expires during nested)",
                                    NestedDelayMode::waitblit_outer_short);
    bool b = test_nested_delay_case("Delay(5) -> VBlank Delay(1) with L6 CIA (outer expires on time after nested)",
                                    NestedDelayMode::delay_outer_long);
    bool c = test_nested_delay_case("Delay(5) -> VBlank Delay(1) nested CreateIORequest OOM fallback",
                                    NestedDelayMode::delay_nested_oom);
    bool d = test_nested_delay_case("Delay(5) -> VBlank Delay(2) fault reaps both timer requests",
                                    NestedDelayMode::delay_nested_fault);
    return a && b && c && d;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "wait-arm"))
        return test_wait_arm() ? 0 : 1;
    bool vbl = test_case("runnable VBlank", 3, false);
    bool wait = test_case("blocked Wait", 3, true);
    bool cia = test_case("runnable CIA-A", 2, false);
    bool saturated = test_case("blocked Wait with all user signals allocated", 0, true, true);
    bool nested = test_nested_delay();
    bool ok = vbl && wait && cia && saturated && nested;
    for (auto mode : {TimerCase::single, TimerCase::shared, TimerCase::abort,
                      TimerCase::ignored, TimerCase::foreign})
    {
        ok &= test_case("timer WaitIO", 3, true, true, ArmInWait::none, mode);
        ok &= test_case("timer DoIO", 3, true, true, ArmInWait::none, mode, true);
    }
    if (argc == 2 && !strcmp(argv[1], "child-irq"))
        return ok ? 0 : 1;
    return test_wait_arm() && ok ? 0 : 1;
}
