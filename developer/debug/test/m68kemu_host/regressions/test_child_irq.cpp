/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Run 68k child code on Moira with a deterministic E-clock and native Wait.
*/
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#include <exec/devices.h>
#include <hardware/cia.h>
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <vector>

#define M68KEMU_HOST_WITH_MOIRA
#define M68KEMU_HOST_CUSTOM_IO
#include "m68kemu_host_stubs.inc"
#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"

extern "C" {
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }
}

static constexpr UBYTE TIMER_SIGBIT = 5;
static constexpr ULONG TIMER_SIG = 1u << TIMER_SIGBIT, APP_SIG = 1u << 2;
static constexpr ULONG COUNTER = 0x3000, SERVER = 0x3200, HANDLER = 0x3400;
static constexpr ULONG CHILD = 0x4000, SYS_BASE = 0x5000, CHILD_STACK = 0xF000;
static constexpr ULONG CLOCK_START = 1000, VBL_US = 20000;
static char parent_marker, child_marker;
static auto *const parent_task = reinterpret_cast<struct Task *>(&parent_marker);
static auto *const child_task = reinterpret_cast<struct Task *>(&child_marker);

struct TestHost
{
    M68KEmuContext *ctx = nullptr;
    ULONG now = CLOCK_START, read_step = 0;
    ULONG app_signal_at = CLOCK_START + 45000;
    struct IORequest *timer = nullptr;
    void *waiting_cpu = nullptr;
    ULONG timer_at = 0;
    unsigned waits = 0, timer_wakes = 0;
    bool context_ok = true;
    std::vector<ULONG> irq_times;
    std::vector<UWORD> irq_levels;
};
static TestHost host;

struct MsgPort *CreateMsgPort()
{
    auto *port = static_cast<struct MsgPort *>(calloc(1, sizeof(struct MsgPort)));
    if (port)
    {
        port->mp_Node.ln_Type = NT_MSGPORT;
        port->mp_SigBit = TIMER_SIGBIT;
        port->mp_SigTask = FindTask(NULL);
        NEWLIST(&port->mp_MsgList);
    }
    return port;
}

void DeleteMsgPort(struct MsgPort *port) { free(port); }

struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size)
{
    auto *io = static_cast<struct IORequest *>(calloc(1, size));
    if (io)
        io->io_Message.mn_ReplyPort = port;
    return io;
}

void DeleteIORequest(struct IORequest *io) { free(io); }

LONG OpenDevice(CONST_STRPTR name, ULONG, struct IORequest *io, ULONG)
{
    static struct Device timer_device;
    if (strcmp(name, "timer.device"))
        return -1;
    io->io_Device = &timer_device;
    return 0;
}

void CloseDevice(struct IORequest *) {}
struct IORequest *CheckIO(struct IORequest *io) { return io == host.timer ? nullptr : io; }
void AbortIO(struct IORequest *io) { if (io == host.timer) host.timer = nullptr; }
void WaitIO(struct IORequest *io) { assert(CheckIO(io)); }
void DoIO(struct IORequest *) { abort(); }
struct Message *GetMsg(struct MsgPort *) { return nullptr; }

void SendIO(struct IORequest *io)
{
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

static ULONG Wait(ULONG sigs)
{
    ++host.waits;
    assert(host.waits <= 12 && !host.ctx->gil.ss_Owner);
    host.waiting_cpu = host.ctx->orphan.cur_cpu;
    if ((sigs & TIMER_SIG) && host.timer && host.timer_at < host.app_signal_at)
    {
        host.now = host.timer_at;
        host.timer = nullptr;
        host.timer_wakes++;
        return TIMER_SIG;
    }
    assert(sigs & APP_SIG);
    host.now = host.app_signal_at;
    return APP_SIG;
}

static ULONG SetSignal(ULONG, ULONG) { return 0; }
static void window_flags_in(M68KEmuContext *) {}
#include "wait.inc"

static IPTR probe_irq(M68KEmuContext *ctx, void *cpu)
{
    UWORD sr = M68KEmu_GetSR(cpu);
    unsigned level = (sr >> 8) & 7;
    unsigned depth = host.waiting_cpu ? 1 : 0;
    host.irq_times.push_back(host.now);
    host.irq_levels.push_back(level);
    host.context_ok &= (sr & 0x2000) && (ctx->chipset.irq_active & (1u << level)) &&
        ctx->gil.ss_Owner == child_task && ctx->orphan.cur_cpu == cpu &&
        ctx->orphan.task == child_task && ctx->orphan.nest_depth == depth &&
        cpu != host.waiting_cpu && !ctx->running;
    return 0;
}

const struct M68KThunkEntry m68kemu_thunks_exec[] = {
    {6, probe_irq}, {318, thunk_exec_Wait_m}
};
const ULONG m68kemu_thunks_exec_count = 2;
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

static bool test_case(const char *label, unsigned level, bool park)
{
    struct M68KEmuLibBase base = {};
    auto ctx = std::unique_ptr<M68KEmuContext, decltype(&M68KEmu_DestroyContext)>(
        M68KEmu_CreateContext(&base), M68KEmu_DestroyContext);
    assert(ctx);
    host = {};
    host.ctx = ctx.get();
    ctx->emu_task = parent_task;
    ctx->orphan.task = child_task;
    ctx->m68k_sysbase = SYS_BASE;
    ctx->num_libs = 1;
    auto &exec = ctx->libs[0];
    strcpy(exec.name, "exec.library");
    exec.jt_start = SYS_BASE - 318;
    exec.m68k_addr = SYS_BASE;
    exec.thunks = m68kemu_thunks_exec;
    exec.num_thunks = m68kemu_thunks_exec_count;
    guest_code(ctx.get(), SYS_BASE - 318, {0xA000});
    guest_code(ctx.get(), SYS_BASE - 6, {0xA000});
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
    if (level == 3)
        m68k_chipset_add_int_server(ctx.get(), INTB_VERTB, SERVER);
    else
    {
        m68k_cia_vector(ctx.get(), 0, CIAICRB_TA, SERVER, TRUE);
        m68k_chipset_write8(ctx.get(), 0xBFE401, 0xE8, CHILD);
        m68k_chipset_write8(ctx.get(), 0xBFE501, 0x03, CHILD);
        m68k_chipset_write8(ctx.get(), 0xBFEE01, 0x10 | CIACRAF_START | CIACRAF_RUNMODE, CHILD);
        assert(ctx->chipset.cia[0].timer[0].counter == 1000);
        assert(ctx->chipset.cia[0].timer[0].control & CIACRAF_START);
    }
    m68k_gil_release(ctx.get());

    if (park)
    {
        /* MOVEQ #4,D0; JSR -318(A6); MOVE.L D0,8(A2); MOVE.L (A2),D0; RTS */
        guest_code(ctx.get(), CHILD, {0x7004, 0x4EAE, 0xFEC2, 0x2540, 0x0008, 0x2012, 0x4E75});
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
    m68k_ts_timers_free(&ctx->orphan);

    ULONG count = m68k_read32(ctx.get(), COUNTER);
    assert(!ctx->faulted && result == count);
    assert(m68k_read32(ctx.get(), COUNTER + 8) == (park ? APP_SIG : 0xFFFF));
    bool ok = count > 0 && result == count && count == host.irq_levels.size() &&
        host.context_ok && !ctx->chipset.irq_active &&
        !ctx->orphan.nest_depth && !ctx->orphan.cur_cpu;
    for (UWORD actual : host.irq_levels)
        ok &= actual == level;
    if (park)
        ok &= host.irq_times == std::vector<ULONG>{CLOCK_START + VBL_US, CLOCK_START + 2 * VBL_US} &&
            host.waits == 3 && host.timer_wakes == 2;
    if (level == 2)
        ok &= count == 1;
    std::printf("%s: %s (counter %lu, result %lu, timer wakes %u)\n", ok ? "PASS" : "FAIL",
                label, (unsigned long)count, (unsigned long)result, host.timer_wakes);
    return ok;
}

int main()
{
    bool vbl = test_case("runnable VBlank", 3, false);
    bool wait = test_case("blocked Wait", 3, true);
    bool cia = test_case("runnable CIA-A", 2, false);
    return vbl && wait && cia ? 0 : 1;
}
