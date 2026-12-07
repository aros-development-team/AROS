/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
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
#include "m68kemu_host_stubs.inc"
#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"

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

struct TestHost
{
    M68KEmuContext *ctx = nullptr;
    ULONG now = CLOCK_START, read_step = 0;
    ULONG app_signal_at = CLOCK_START + 45000;
    struct M68KTaskState *child = nullptr;
    struct IORequest *timer = nullptr;
    struct IORequest *console = nullptr, *console_pending = nullptr;
    unsigned console_opens = 0, console_closes = 0, console_sleeps = 0;
    bool console_signalless = false;
    void *waiting_cpu = nullptr;
    ULONG timer_at = 0;
    unsigned waits = 0, timer_wakes = 0;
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
    auto *io = static_cast<struct IORequest *>(calloc(1, size));
    if (io)
        io->io_Message.mn_ReplyPort = port;
    return io;
}

void DeleteIORequest(struct IORequest *io) { free(io); }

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
struct IORequest *CheckIO(struct IORequest *io)
{
    return io == host.timer || io == host.console_pending ? nullptr : io;
}
void AbortIO(struct IORequest *io) { if (io == host.timer) host.timer = nullptr; }
LONG WaitIO(struct IORequest *io)
{
    assert(CheckIO(io));
    if (io == host.console)
        assert(io->io_Message.mn_ReplyPort->mp_Flags == PA_IGNORE);
    return io->io_Error;
}
LONG DoIO(struct IORequest *io)
{
    auto *port = io->io_Message.mn_ReplyPort;
    assert(io == host.console && port->mp_Flags == PA_SIGNAL && port->mp_SigTask == FindTask(NULL));
    io->io_Error = 0;
    return io->io_Error;
}
struct Message *GetMsg(struct MsgPort *) { return nullptr; }

void BeginIO(struct IORequest *) { std::abort(); }

void SendIO(struct IORequest *io)
{
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (io == host.console)
    {
        auto *port = io->io_Message.mn_ReplyPort;
        assert(port->mp_Flags == PA_IGNORE && !port->mp_SigTask && !host.console_pending);
        host.console_pending = io;
        return;
    }
    assert(io->io_Command == TR_ADDREQUEST && !host.timer);
    auto *req = reinterpret_cast<struct timerequest *>(io);
    host.timer_at = host.now + req->tr_time.tv_secs * 1000000 + req->tr_time.tv_micro;
    assert(host.timer_at > host.now);
    host.timer = io;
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
    assert(!!host.timer == (host.arm_in_wait == ArmInWait::earlier_cia));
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
    assert(host.waits <= 12 && !host.ctx->gil.owner);
    host.waiting_cpu = host.child->cur_cpu;
    if (host.waits == 1 && host.arm_in_wait != ArmInWait::none)
        arm_while_waiting();
    ULONG pending = child_task->tc_SigRecvd & sigs;
    if (pending)
    {
        child_task->tc_SigRecvd &= ~pending;
        return pending;
    }
    if (host.timer && host.timer_at < host.app_signal_at)
    {
        auto *port = host.timer->io_Message.mn_ReplyPort;
        ULONG mask = 1u << port->mp_SigBit;
        assert((sigs & mask) && port->mp_Flags == PA_SIGNAL && port->mp_SigTask == child_task);
        host.now = host.timer_at;
        host.timer->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        host.timer = nullptr;
        host.timer_wakes++;
        return mask;
    }
    assert(sigs & APP_SIG);
    host.now = host.app_signal_at;
    /* Model a private wake pending when the guest signal arrives. */
    return sigs & WAIT_SIGS;
}

void Delay(ULONG ticks)
{
    assert(ticks == 1 && host.console_pending && !host.ctx->gil.owner);
    host.console_pending->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    host.console_pending = nullptr;
    ++host.console_sleeps;
}

static IPTR probe_irq(M68KEmuContext *ctx, void *cpu)
{
    UWORD sr = M68KEmu_GetSR(cpu);
    unsigned level = (sr >> 8) & 7;
    unsigned depth = host.waiting_cpu ? 1 : 0;
    host.irq_times.push_back(host.now);
    host.irq_levels.push_back(level);
    host.context_ok &= (sr & 0x2000) && (ctx->chipset.irq_active & (1u << level)) &&
        ctx->gil.owner == child_task && host.child->cur_cpu == cpu &&
        host.child->task == child_task && host.child->nest_depth == depth &&
        cpu != host.waiting_cpu && !ctx->running;
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_exec[] = {
    {6, probe_irq}, {318, child_irq_wait_thunk}, {444, m68k_OpenDevice},
    {450, m68k_CloseDevice}, {456, m68k_DoIO}, {462, m68k_SendIO}, {474, m68k_WaitIO}
};
const ULONG m68kemu_thunks_exec_count = sizeof(m68kemu_thunks_exec) / sizeof(*m68kemu_thunks_exec);
const struct M68KThunkEntry m68kemu_thunks_dos[] = {{0, nullptr}};
const ULONG m68kemu_thunks_dos_count = 0;

static void guest_code(M68KEmuContext *ctx, ULONG addr, std::initializer_list<UWORD> words)
{
    for (UWORD op : words)
    {
        m68k_write16(ctx, addr, op);
        addr += 2;
    }
}

static bool test_case(const char *label, unsigned level, bool park, bool saturated = false,
                      ArmInWait arm_in_wait = ArmInWait::none)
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

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "wait-arm"))
        return test_wait_arm() ? 0 : 1;
    bool vbl = test_case("runnable VBlank", 3, false);
    bool wait = test_case("blocked Wait", 3, true);
    bool cia = test_case("runnable CIA-A", 2, false);
    bool saturated = test_case("blocked Wait with all user signals allocated", 0, true, true);
    bool ok = vbl && wait && cia && saturated;
    if (argc == 2 && !strcmp(argv[1], "child-irq"))
        return ok ? 0 : 1;
    return test_wait_arm() && ok ? 0 : 1;
}
