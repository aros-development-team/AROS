/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Baseline CIA and beam trace plus custom control register checks. The
    runner selects the production code and supplies native I/O, a clock
    and CPU state for the memory callbacks and IRQ poll.
*/
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <aros/debug.h>
#include <devices/audio.h>
#include <devices/timer.h>
#include <exec/errors.h>
#include <exec/tasks.h>
#include <hardware/intbits.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"

/* Load the host debug header before giving its no-op a statement body. */
#undef bug
#define bug(...) ((void)0)

using u8 = UBYTE;
using u16 = UWORD;
using u32 = ULONG;

struct Device { int unused; };
static Device timer_device, audio_device;
static struct Task test_task;
struct Task *m68kemu_host_task = &test_task;
#ifndef CHIPSET_BLITTER_BUS
void m68k_chipset_wake_waiters(struct M68KEmuContext *) {}
#endif
BOOL m68k_eng_wait_idle(struct M68KEmuContext *) { std::abort(); }
static ULONG clock_lo, clock_hi;
static constexpr ULONG clock_frequency = 709379;
static ULONG clock_hz = clock_frequency;
static unsigned checks, failures;

static void expect(const char *label, ULONG got, ULONG golden)
{
    ++checks;
    std::printf("%s %08x\n", label, got);
    if (got != golden)
    {
        std::fprintf(stderr, "%s: got %08x, expected %08x\n", label, got, golden);
        ++failures;
    }
}

using AudioEvent = std::array<ULONG, 9>;
static std::vector<AudioEvent> audio_events;
static UBYTE *audio_memory;
static std::array<struct IORequest *, ADHARD_CHANNELS> audio_pending;
static bool audio_async, audio_busy;
static bool track_audio_replies;
static unsigned queued_audio_replies, bad_audio_unlinks;
static unsigned audio_opens, audio_closes, audio_aborts;
static unsigned pervol_waits;
static unsigned allocated_ports;
static UBYTE audio_open_mask;
static BYTE audio_open_priority;
static UWORD audio_key = 0x42;
static bool audio_stolen;

enum class DelayedAudioOp { abort_write, flush, close, pervol };

struct DelayedAudioReply
{
    DelayedAudioOp op;
    std::mutex lock;
    std::condition_variable changed;
    struct IORequest *waiting = nullptr;
    bool replied = false, timed_out = false, guest_ran = false;
    ULONG signal = 0;
};

static DelayedAudioReply *delayed_audio;
static struct IORequest *delayed_request;
static constexpr auto audio_timeout = std::chrono::seconds(1);

#ifdef CHIPSET_BLITTER_BUS
static ULONG Wait(ULONG);
static void Signal(struct Task *, ULONG);
#else
static ULONG Wait(ULONG) { std::abort(); }
static void Signal(struct Task *, ULONG) { std::abort(); }

void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    if (ctx->gil.owner && ctx->gil.owner != FindTask(NULL))
        std::abort();
    ctx->gil.owner = FindTask(NULL);
    ++ctx->gil.depth;
}

void m68k_gil_release(struct M68KEmuContext *ctx)
{
    if (ctx->gil.owner != FindTask(NULL) || !ctx->gil.depth)
        std::abort();
    if (--ctx->gil.depth == 0)
        ctx->gil.owner = nullptr;
}

void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    m68k_gil_release(ctx);
}
#endif

static void record_audio(struct IORequest *io)
{
    auto *audio = reinterpret_cast<struct IOAudio *>(io);
    ULONG offset = io->io_Command == CMD_WRITE ?
        static_cast<ULONG>(reinterpret_cast<IPTR>(audio->ioa_Data) -
            reinterpret_cast<IPTR>(audio_memory)) : 0;
    audio_events.push_back({io->io_Command, static_cast<ULONG>(reinterpret_cast<IPTR>(io->io_Unit)),
        static_cast<ULONG>(audio->ioa_AllocKey), io->io_Flags, offset, audio->ioa_Length,
        audio->ioa_Period, audio->ioa_Volume, audio->ioa_Cycles});
}

struct MsgPort *CreateMsgPort()
{
    auto *port = static_cast<struct MsgPort *>(std::calloc(1, sizeof(struct MsgPort)));
    if (port)
    {
        ++allocated_ports;
        port->mp_Node.ln_Type = NT_MSGPORT;
    }
    return port;
}

void DeleteMsgPort(struct MsgPort *port) { std::free(port); }

struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size)
{
    auto *io = static_cast<struct IORequest *>(std::calloc(1, size));
    if (io)
    {
        io->io_Message.mn_ReplyPort = port;
        io->io_Message.mn_Length = size;
    }
    return io;
}

void DeleteIORequest(struct IORequest *io) { std::free(io); }

LONG OpenDevice(CONST_STRPTR name, ULONG, struct IORequest *io, ULONG)
{
    if (std::strcmp(reinterpret_cast<const char *>(name), AUDIONAME) != 0)
    {
        io->io_Device = &timer_device;
        return 0;
    }

    auto *audio = reinterpret_cast<struct IOAudio *>(io);
    ++audio_opens;
    audio_open_mask = audio->ioa_Length == 1 && audio->ioa_Data ? *audio->ioa_Data : 0;
    audio_open_priority = io->io_Message.mn_Node.ln_Pri;
    if (audio_busy)
        return ADIOERR_ALLOCFAILED;
    if (audio_open_mask)
    {
        if (audio_stolen)
        {
            ++audio_key;
            audio_stolen = false;
        }
        io->io_Unit = reinterpret_cast<struct Unit *>(static_cast<IPTR>(audio_open_mask));
        audio->ioa_AllocKey = audio_key;
    }
    io->io_Device = &audio_device;
    return 0;
}

static void delay_native_reply(struct IORequest *io)
{
    delayed_request = io;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io->io_Flags &= ~IOF_QUICK;
}

void CloseDevice(struct IORequest *io)
{
    if (io->io_Device == &audio_device)
    {
        for (auto *pending : audio_pending)
            if (pending)
                std::abort();
        ++audio_closes;
        if (delayed_audio && delayed_audio->op == DelayedAudioOp::close)
        {
            delay_native_reply(io);
            WaitIO(io);
        }
    }
}

struct IORequest *CheckIO(struct IORequest *io)
{
    for (auto *pending : audio_pending)
        if (pending == io)
            return nullptr;
    return io;
}

void AbortIO(struct IORequest *io)
{
    for (auto &pending : audio_pending)
    {
        if (pending == io)
        {
            if (delayed_audio && delayed_audio->op == DelayedAudioOp::abort_write)
                delay_native_reply(io);
            else
            {
                pending = nullptr;
                if (track_audio_replies)
                {
                    auto &list = io->io_Message.mn_ReplyPort->mp_MsgList;
                    auto &node = io->io_Message.mn_Node;
                    node.ln_Succ = reinterpret_cast<struct Node *>(&list.lh_Tail);
                    node.ln_Pred = list.lh_TailPred;
                    node.ln_Pred->ln_Succ = &node;
                    list.lh_TailPred = &node;
                    node.ln_Type = NT_REPLYMSG;
                    ++queued_audio_replies;
                }
            }
            ++audio_aborts;
            return;
        }
    }
    std::abort();
}

void WaitIO(struct IORequest *io)
{
    if (io->io_Command == ADCMD_PERVOL)
        ++pervol_waits;
    if (io == delayed_request && delayed_audio)
    {
        auto &reply = *delayed_audio;
        auto *port = io->io_Message.mn_ReplyPort;
        const ULONG mask = 1UL << port->mp_SigBit;
        std::unique_lock lock(reply.lock);
        reply.waiting = io;
        reply.changed.notify_one();
        while (io->io_Message.mn_Node.ln_Type == NT_MESSAGE)
        {
            /* AROS WaitIO sleeps for the port signal. Merely changing the
               node to NT_REPLYMSG cannot return a task from Exec Wait. */
            if (!reply.changed.wait_for(lock, audio_timeout, [&] { return reply.signal & mask; }))
            {
                reply.timed_out = true;
                reply.waiting = nullptr;
                reply.changed.notify_one();
                for (auto &pending : audio_pending)
                    if (pending == io)
                        pending = nullptr;
                break;
            }
        }
        delayed_request = nullptr;
        return;
    }
    if (!CheckIO(io))
        std::abort();
    auto &node = io->io_Message.mn_Node;
    if (track_audio_replies && node.ln_Type == NT_REPLYMSG)
    {
        if (!node.ln_Succ || !node.ln_Pred ||
            node.ln_Pred->ln_Succ != &node || node.ln_Succ->ln_Pred != &node)
        {
            ++bad_audio_unlinks;
            return;
        }
        node.ln_Pred->ln_Succ = node.ln_Succ;
        node.ln_Succ->ln_Pred = node.ln_Pred;
        node.ln_Succ = node.ln_Pred = nullptr;
        --queued_audio_replies;
    }
}

void BeginIO(struct IORequest *io)
{
    record_audio(io);
    io->io_Error = 0;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (audio_stolen && (io->io_Command == CMD_READ || io->io_Command == CMD_WRITE))
    {
        io->io_Unit = nullptr;
        io->io_Error = ADIOERR_NOALLOCATION;
    }
    if (delayed_audio && ((delayed_audio->op == DelayedAudioOp::flush && io->io_Command == CMD_FLUSH) ||
                          (delayed_audio->op == DelayedAudioOp::pervol && io->io_Command == ADCMD_PERVOL)))
    {
        delay_native_reply(io);
        return;
    }
    if (!audio_async || io->io_Command != CMD_WRITE || io->io_Error)
    {
        if (!(io->io_Flags & IOF_QUICK))
            io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        return;
    }
    if (io->io_Device != &audio_device)
        std::abort();
    for (unsigned ch = 0; ch < audio_pending.size(); ++ch)
    {
        if (reinterpret_cast<IPTR>(io->io_Unit) == (1U << ch) && !audio_pending[ch])
        {
            audio_pending[ch] = io;
            return;
        }
    }
    std::abort();
}

/* Match Exec's flag reset before entering the native device. */
void SendIO(struct IORequest *io)
{
    io->io_Flags = 0;
    io->io_Message.mn_Node.ln_Type = 0;
    BeginIO(io);
}

void DoIO(struct IORequest *io)
{
    io->io_Flags = IOF_QUICK;
    io->io_Message.mn_Node.ln_Type = 0;
    BeginIO(io);
    if (!(io->io_Flags & IOF_QUICK))
        WaitIO(io);
}
struct Message *GetMsg(struct MsgPort *) { return nullptr; }
ULONG m68kemu_host_read_eclock(struct Device *device, struct EClockVal *value)
{
    if (device != &timer_device) std::abort();
    value->ev_hi = clock_hi;
    value->ev_lo = clock_lo;
    return clock_hz;
}

void m68k_low_write_trap(struct M68KEmuContext *, ULONG, const char *) { std::abort(); }
void m68k_planar_touch(struct M68KEmuContext *, ULONG, ULONG) { std::abort(); }

BOOL m68k_task_removed(M68KEmuContext *) { return FALSE; }

#include "chipset.inc"
#include "constants.inc"

struct MemoryCallbacks
{
    virtual u8 read8(u32) const = 0;
    virtual u16 read16(u32) const = 0;
    virtual void write8(u32, u8) const = 0;
    virtual void write16(u32, u16) const = 0;
    virtual void didJumpToVector(int, u32) {}
};

struct AROSMoira : MemoryCallbacks
{
    M68KEmuContext *ctx;
    u32 pc0 = 0;
    ULONG d0 = 0, d1 = 0, a0 = 0, a1 = 0, a5 = 0, a6 = 0, isp = 0;
    unsigned ipl = 0;
    unsigned cause_calls = 0;
    struct { unsigned ipl; } reg = {};
    bool nested = false, nested_done = false, nested_returned = false;
    /* The program's own CPU: the input handler guards let every access through. */
    M68KTaskState task_state = {};
    M68KTaskState *ts = &task_state;
    mutable const char *input_failure = nullptr;

    explicit AROSMoira(M68KEmuContext *context) : ctx(context) {}
    void failInput(const char *reason) const { if (!input_failure) input_failure = reason; }
    u32 getPC0() const { return pc0; }
    void setPC0(u32 pc) { pc0 = pc; }
    u16 getSR() const { return sr; }
    u16 sr = 0;
    ULONG getD(int) const { return d0; }
    void setD(int reg, ULONG val) { (reg == 0 ? d0 : d1) = val; }
    void setA(int reg, ULONG val)
    {
        switch (reg)
        {
            case 0: a0 = val; break;
            case 1: a1 = val; break;
            case 5: a5 = val; break;
            case 6: a6 = val; break;
            default: std::abort();
        }
    }
    ULONG getA(int) const { return a1; }
    unsigned getIPL() const { return ipl; }
    void setIPL(unsigned level) { ipl = level; }
    void setISP(ULONG stack) { isp = stack; }
    void engSetPC(u32 pc) { setPC0(pc); }
    void restoreLineAVector() {}
    void dispatchTrapCode(int) {}

#include "methods.inc"
};

#include "engine.inc"
#include "irq_stub.inc"

M68KTaskState *m68k_ts(M68KEmuContext *ctx) { return &ctx->orphan; }

ULONG M68KEmu_Call68k(M68KEmuContext *, void *outer, ULONG entry, const ULONG regs[15])
{
    auto &cpu = *static_cast<AROSMoira *>(outer);
    ++cpu.cause_calls;
    cpu.a1 = regs[9];
    cpu.a5 = entry;
    return 0;
}

#undef THUNK_D
#undef THUNK_A
#define THUNK_D(n) (static_cast<AROSMoira *>(cpu)->d0)
#define THUNK_A(n) (static_cast<AROSMoira *>(cpu)->a1)
#include "thunks.inc"

static void poll(AROSMoira &cpu, ULONG pc, unsigned long icount, bool eng_poll = false)
{
    auto *ctx = cpu.ctx;
    (void)pc;
#include "irq.inc"
    (void)ctx;  // Used by the generated IRQ poll above.
}

static ULONG enter_vector(AROSMoira &cpu, int vector, ULONG address)
{
    cpu.setPC0(address);
#ifdef CHIPSET_CONTROL_REGS
    cpu.didJumpToVector(vector, address);
#endif
    return cpu.getPC0();
}

/* Adapt the old fixed callbacks to the same observations. The tests below
   run on both revisions and always require the requested behavior. */
#ifdef CHIPSET_EXEC_IRQ
static constexpr ULONG vbl_entry = M68KEMU_IRQ_STUB;
[[maybe_unused]] static constexpr ULONG cia_entry[] = {M68KEMU_IRQ_STUB, M68KEMU_IRQ_STUB};
#else
static constexpr ULONG vbl_entry = M68KEMU_VBL_STUB;
static constexpr ULONG cia_entry[] = {M68KEMU_CIAA_STUB, M68KEMU_CIA_STUB};
#endif

static IPTR exec_irq(AROSMoira &cpu, unsigned lvo, ULONG source, ULONG interrupt)
{
    cpu.d0 = source;
    cpu.a1 = interrupt;
    for (const auto &thunk : irq_thunks)
        if (thunk.lvo == lvo)
            return thunk.thunk(cpu.ctx, &cpu);
    return 0;  /* the unbridged guest slot has no effect */
}

static void install_default_irq_vectors(M68KEmuContext *ctx)
{
#ifdef CHIPSET_EXEC_IRQ
    install_chipset_irq(ctx);
#else
    m68k_write32(ctx, 26 * 4, cia_entry[0]);
    m68k_write32(ctx, 27 * 4, vbl_entry);
    m68k_write32(ctx, 30 * 4, cia_entry[1]);
#endif
}

static bool start_irq(AROSMoira &cpu, unsigned level)
{
    auto *ctx = cpu.ctx;
    ULONG entry = m68k_read32(ctx, (24 + level) * 4);
    if (!entry || enter_vector(cpu, 24 + level, entry) != entry)
        return false;
#ifdef CHIPSET_EXEC_IRQ
    cpu.sr = 0x2000 | (level << 8);
    cpu.setPC0(M68KEMU_IRQ_FIRST);
    cpu.stepChipsetIRQ();
    return cpu.getPC0() == M68KEMU_IRQ_CALL;
#else
    cpu.a0 = M68KEMU_CUSTOM_BASE;
    cpu.a6 = ctx->m68k_sysbase;
    if (level == 3)
    {
        cpu.a1 = m68k_read32(ctx, M68KEMU_VBL_DATA);
        cpu.a5 = m68k_read32(ctx, M68KEMU_VBL_CODE);
    }
    else
    {
        cpu.a1 = m68k_read32(ctx, level == 2 ? M68KEMU_CIAA_DATA : M68KEMU_CIA_DATA);
        cpu.a5 = m68k_read32(ctx, level == 2 ? M68KEMU_CIAA_CODE : M68KEMU_CIA_CODE);
    }
    return cpu.a5 != 0;
#endif
}

/* A server returns D0 and the condition codes of its last instruction:
   moveq leaves Z set exactly when D0 is zero, unless zero says otherwise. */
static bool return_irq(AROSMoira &cpu, unsigned level, ULONG result, int zero = -1)
{
#ifdef CHIPSET_EXEC_IRQ
    constexpr UWORD zero_flag = 1U << 2;
    cpu.sr = 0x2000 | (level << 8) | ((zero < 0 ? result == 0 : zero != 0) ? zero_flag : 0);
    cpu.d0 = result;
    cpu.setPC0(M68KEMU_IRQ_RETURN);
    cpu.stepChipsetIRQ();
    return cpu.getPC0() == M68KEMU_IRQ_CALL;
#else
    (void)result;
    (void)zero;
    if (level == 3)
        cpu.write16(0xDFF09C, INTF_VERTB);
    else
        poll(cpu, cia_entry[level == 6] + M68KEMU_CIA_RTE, 1);
    return false;
#endif
}

static ULONG cia_reg(unsigned chip, unsigned reg)
{
    return (chip ? 0xBFD000 : 0xBFE001) + (reg << 8);
}

static void test_beam(AROSMoira &cpu, AROSMoira &other)
{
    expect("first beam read advances twice", cpu.read16(0xDFF006), 0x0002);
    ULONG value = 0;
    expect("engine high-byte read status", M68KEmu_EngineRead(nullptr, &cpu, 0xDFF016, 1, 0x800, &value), 0);
    expect("POTGOR high", value, 0x55);
    expect("POTGOR low", cpu.read8(0xDFF017), 0);
    expect("odd custom word offset", cpu.read16(0xDFF017), 0x5500);
    cpu.write8(0xDFF02A, 0x80);
    cpu.write8(0xDFF02D, 0xFF);
    expect("beam byte writes still dropped without extra ticks", cpu.read16(0xDFF006), 0x000A);
    expect("engine VPOSW status", M68KEmu_EngineWrite(nullptr, &cpu, 0xDFF02A, 2, 0x8001, 0x802), 0);
    cpu.write16(0xDFF02C, 0x38E2);
    expect("beam wraps at last PAL line", cpu.read16(0xDFF006), 0x0001);
    expect("wrap toggles LOF", cpu.read16(0xDFF004), 0);
    expect("high custom address does not decode", cpu.read16(0x01DFF016), 0);
    expect("beam state belongs to this context", other.read16(0xDFF006), 0x0002);
}

#ifdef CHIPSET_CONTROL_REGS
static void test_startup_softint(AROSMoira &cpu, ULONG node)
{
    constexpr ULONG intena = 0xDFF09A, intreq = 0xDFF09C, intreqr = 0xDFF01E;
    if ((cpu.read16(0xDFF01C) & INTF_SOFTINT) && !(cpu.read16(intreqr) & INTF_SOFTINT))
    {
        cpu.a1 = node;
        thunk_exec_Cause(cpu.ctx, &cpu);
    }
    poll(cpu, 0x800, 1);
    expect("Cause on an idle enabled SOFTINT calls once without an IRQ",
           cpu.cause_calls == 1 && cpu.a5 == 0x800 && cpu.a1 == 0x900 &&
           !(cpu.read16(intreqr) & INTF_SOFTINT) && !cpu.ipl, 1);

    cpu.write16(intreq, INTF_SETCLR | INTF_SOFTINT);
    poll(cpu, 0x800, 1);
    expect("startup SOFTINT is visible without dispatching an unowned request",
           (cpu.read16(0xDFF01C) & INTF_SOFTINT) && (cpu.read16(intreqr) & INTF_SOFTINT) &&
           !cpu.ipl, 1);
    cpu.write16(intena, INTF_SOFTINT);
    const UWORD masked = cpu.read16(0xDFF01C);
    cpu.write16(intena, INTF_SETCLR | INTF_SOFTINT);
    poll(cpu, 0x800, 1);
    const ULONG target = enter_vector(cpu, 25, m68k_read32(cpu.ctx, 25 * 4));
    expect("an explicit SOFTINT after Cause returns without a second call",
           masked == 0x6028 && cpu.read16(0xDFF01C) == 0x602C && cpu.ipl == 1 &&
           target == M68KEMU_RTE_ADDR &&
           !(cpu.read16(intreqr) & INTF_SOFTINT) && cpu.cause_calls == 1, 1);
    cpu.write16(intreq, INTF_SOFTINT);
}

static void test_startup_vblank(AROSMoira &cpu, ULONG node)
{
    constexpr ULONG intena = 0xDFF09A, intenar = 0xDFF01C, intreqr = 0xDFF01E;
    poll(cpu, 0x800, 1024);
    clock_lo += clock_frequency / 50 + 1;  /* a whole frame whatever its phase */
    poll(cpu, 0x800, 1024);
    expect("startup VERTB latches without raising an unowned IRQ",
           (cpu.read16(intenar) & INTF_VERTB) && (cpu.read16(intreqr) & INTF_VERTB) &&
           !cpu.ipl, 1);
    if (cpu.read16(intenar) & INTF_VERTB)
        exec_irq(cpu, 168, INTB_VERTB, node);
    poll(cpu, 0x800, 1);
    expect("the server added on enabled VERTB takes the frame",
           cpu.ipl == 3 && start_irq(cpu, 3) && cpu.a5 == 0x800 && cpu.a1 == 0x900 &&
           !return_irq(cpu, 3, 0) && !(cpu.read16(intreqr) & INTF_VERTB), 1);

    cpu.write16(intena, INTF_VERTB);
    clock_lo += clock_frequency / 50 + 1;  /* a whole frame whatever its phase */
    poll(cpu, 0x800, 1024);
    const bool masked = !cpu.ipl && !(cpu.read16(intenar) & INTF_VERTB) &&
                        (cpu.read16(intreqr) & INTF_VERTB);
    cpu.write16(intena, INTF_SETCLR | INTF_VERTB);
    poll(cpu, 0x800, 1);
    expect("clearing VERTB holds the next frame until re-enabled",
           masked && cpu.read16(intenar) == 0x602C && cpu.ipl == 3 &&
           start_irq(cpu, 3) && cpu.a5 == 0x800 && !return_irq(cpu, 3, 0), 1);
    exec_irq(cpu, 174, INTB_VERTB, node);
    expect("INTENAR keeps VERTB after the last server is removed",
           cpu.read16(intenar), 0x602C);
    clock_lo += clock_frequency / 50 + 1;  /* a whole frame whatever its phase */
    poll(cpu, 0x800, 1024);
    expect("VERTB left by the removed server raises no unowned IRQ",
           (cpu.read16(intreqr) & INTF_VERTB) && !cpu.ipl, 1);
    if (cpu.read16(intenar) & INTF_VERTB)
        exec_irq(cpu, 168, INTB_VERTB, node);
    poll(cpu, 0x800, 1);
    expect("a server added again on enabled VERTB takes the frame",
           cpu.ipl == 3 && start_irq(cpu, 3) && cpu.a5 == 0x800 && cpu.a1 == 0x900 &&
           !return_irq(cpu, 3, 0) && !(cpu.read16(intreqr) & INTF_VERTB), 1);

    cpu.write16(intena, INTF_VERTB);
    exec_irq(cpu, 174, INTB_VERTB, node);
    expect("VERTB the program cleared stays clear after the remove",
           cpu.read16(intenar), 0x600C);
}

static void test_startup()
{
    auto ctx = std::make_unique<M68KEmuContext>();
    std::array<UBYTE, 0x1000> memory{};
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    AROSMoira cpu(ctx.get());
    clock_lo = 1000;
    m68k_chipset_start(ctx.get());
    expect("initial INTENAR", cpu.read16(0xDFF01C), 0x602C);
    expect("initial DMACONR", cpu.read16(0xDFF002), 0x03F0);
    expect("initial POTGOR", cpu.read16(0xDFF016), 0x5500);
    install_default_irq_vectors(ctx.get());
    constexpr ULONG node = 0x400;
    m68k_write32(ctx.get(), node + 14, 0x900);
    m68k_write32(ctx.get(), node + 18, 0x800);
    test_startup_softint(cpu, node);
    test_startup_vblank(cpu, node);
    m68k_chipset_close(ctx.get());
}

static void test_adkcon()
{
    constexpr ULONG adkcon = 0xDFF09E, adkconr = 0xDFF010;
    constexpr UWORD setclr = 0x8000, control_bits = 0x7FFF;
    auto ctx = std::make_unique<M68KEmuContext>();
    AROSMoira cpu(ctx.get());

    m68k_chipset_start(ctx.get());
    expect("initial ADKCONR", cpu.read16(adkconr), 0x1100);
    cpu.write16(adkcon, setclr | 1);
    expect("ADKCONR reads the bit ADKCON set", cpu.read16(adkconr), 0x1101);
    m68k_chipset_start(ctx.get());
    expect("a chipset start restores ADKCON", cpu.read16(adkconr), 0x1100);

    cpu.write16(adkcon, 0x1100);
    cpu.write16(adkcon, setclr | 0x0005);
    cpu.write16(adkcon, setclr | 0x4100);
    expect("ADKCON word sets preserve previously set bits", cpu.read16(adkconr), 0x4105);
    cpu.write16(adkcon, 0x0104);
    expect("ADKCON word clear preserves unrelated bits", cpu.read16(adkconr), 0x4001);
    cpu.write16(adkcon, setclr | control_bits);
    expect("ADKCONR reads all control bits without SET/CLR", cpu.read16(adkconr), control_bits);

    cpu.write16(adkcon, control_bits);
    const ULONG byte_status = M68KEmu_EngineWrite(nullptr, &cpu, adkcon + 1, 1, 0xC5, 0x800);
    const UWORD mirrored = cpu.read16(adkconr);
    expect("odd engine ADKCON byte sets bits in both lanes", byte_status == 0 && mirrored == 0x45C5, 1);
    cpu.write8(adkcon, 0x44);
    expect("even ADKCON byte clears bits in both lanes", cpu.read16(adkconr), 0x0181);

    ULONG saved = 0;
    const ULONG read_status = M68KEmu_EngineRead(nullptr, &cpu, adkconr, 2, 0x802, &saved);
    cpu.write16(adkcon, control_bits);
    const UWORD cleared = cpu.read16(adkconr);
    const ULONG write_status = M68KEmu_EngineWrite(nullptr, &cpu, adkcon, 2, setclr | saved, 0x804);
    const ULONG restored = cpu.read16(adkconr);
    expect("ADKCONR save, clear and restore", read_status == 0 && write_status == 0 &&
           saved == 0x0181 && cleared == 0 && restored == saved, 1);
    m68k_chipset_close(ctx.get());
}
#endif

static void test_cia_registers(AROSMoira &cpu, AROSMoira &other)
{
    clock_lo = 0x345;
    expect("CIA-A PRA idle", cpu.read8(cia_reg(0, 0)), 0xFF);
#ifndef TEST_CIA_ICR
    expect("default CIA-A timer A low", cpu.read8(cia_reg(0, 4)), 0xBA);
    expect("default CIA-A timer A high", cpu.read8(cia_reg(0, 5)), 0xFC);
#endif
    expect("CIA-A write status through engine",
           M68KEmu_EngineWrite(nullptr, &cpu, cia_reg(0, 0) + 0x40, 1, 0xA4, 0x804), 0);
    cpu.write8(cia_reg(0, 1), 0x41);
    cpu.write8(cia_reg(0, 2), 0x52);
    cpu.write8(cia_reg(0, 3), 0x63);
    cpu.write8(cia_reg(1, 0), 0xB5);
    expect("CIA-A PRA mirrored byte", cpu.read8(cia_reg(0, 0)), 0xA4);
    expect("CIA-A PRB", cpu.read8(cia_reg(0, 1)), 0x41);
    expect("CIA-A DDRA", cpu.read8(cia_reg(0, 2)), 0x52);
    expect("CIA-A DDRB", cpu.read8(cia_reg(0, 3)), 0x63);
    expect("CIA-B PRA", cpu.read8(cia_reg(1, 0)), 0xB5);
    expect("CIA-A even lane", cpu.read8(cia_reg(0, 0) - 1), 0);
    expect("CIA-B odd lane", cpu.read8(cia_reg(1, 0) + 1), 0);
    expect("CIA word is a memory access", cpu.read16(cia_reg(0, 0)), 0);
    expect("CIA high address does not decode", cpu.read8(0x01000000 + cia_reg(0, 0)), 0);
    expect("CIA state belongs to this context", other.read8(cia_reg(0, 0)), 0xFF);
    cpu.write8(cia_reg(0, 0), 0);
    expect("CIA-A zero PRA fallback", cpu.read8(cia_reg(0, 0)), 0xFF);
#ifndef TEST_CIA_ICR
    cpu.write8(cia_reg(0, 4), 0x34);
    cpu.write8(cia_reg(0, 5), 0x12);
    cpu.write8(cia_reg(1, 6), 0x13);
    clock_lo = 0x101;
    expect("CIA-A latched timer A low", cpu.read8(cia_reg(0, 4)), 0x33);
    expect("CIA-A latched timer A high", cpu.read8(cia_reg(0, 5)), 0x11);
    expect("CIA-B latched timer B low", cpu.read8(cia_reg(1, 6)), 2);
    cpu.write8(cia_reg(0, 8), 0xAA);
    cpu.write8(cia_reg(0, 12), 0xAB);
    cpu.write8(cia_reg(0, 13), 0x81);
    clock_lo = clock_frequency * 2;
    expect("CIA-A TOD 50 Hz and write ignored", cpu.read8(cia_reg(0, 8)), 0x64);
    expect("CIA-B TOD horizontal rate low", cpu.read8(cia_reg(1, 8)), 0x12);
    expect("CIA-B TOD horizontal rate middle", cpu.read8(cia_reg(1, 9)), 0x7A);
    expect("CIA-A SDR write ignored", cpu.read8(cia_reg(0, 12)), 0);
    expect("CIA-A ICR write and readback", cpu.read8(cia_reg(0, 13)), 0);
#endif
}

#ifndef TEST_CIA_ICR
static void test_irq(AROSMoira &cpu)
{
    auto *ctx = cpu.ctx;
    m68k_vbl_close(ctx);
    clock_lo = 1000;
    expect("initial VBlank clock poll opens device", m68k_vbl_due(ctx), 0);
    m68k_write32(ctx, 0x400 + 14, 0xABC123);
    m68k_write32(ctx, 0x400 + 18, 0x123ABC);
    m68k_write32(ctx, 0x420 + 14, 0xdef456);
    m68k_write32(ctx, 0x420 + 18, 0x456def);
    cpu.write16(0xDFF09A, INTF_SETCLR | INTF_INTEN);
    cpu.a1 = 0x400;
    cpu.d0 = 5;
    expect("AddIntServer", thunk_exec_AddIntServer(ctx, &cpu), 0);
    expect("VBlank stub address cell", m68k_read32(ctx, M68KEMU_VBL_CODE), 0x123ABC);
    expect("VBlank stub data cell", m68k_read32(ctx, M68KEMU_VBL_DATA), 0xABC123);
    expect("AddIntServer enables VBlank", cpu.read16(0xDFF01C), INTF_INTEN | INTF_VERTB);
    cpu.d0 = 0;
    expect("AddICRVector CIA-A timer A", ciaa_AddICRVector(ctx, &cpu), 0);
    cpu.a1 = 0x420;
    expect("AddICRVector returns existing owner", ciaa_AddICRVector(ctx, &cpu), 0x400);
    cpu.d0 = 1;
    expect("AddICRVector CIA-B timer B", ciab_AddICRVector(ctx, &cpu), 0);
    expect("AbleICR clears A and returns old mask", ciaa_AbleICR(ctx, &cpu), 1);
    cpu.d0 = 0x81;
    expect("SetICR return value", cia_SetICR(ctx, &cpu), 0);
    expect("AbleICR sets A and returns old mask", ciaa_AbleICR(ctx, &cpu), 0);
    cpu.write8(cia_reg(0, 4), 7);
    cpu.write8(cia_reg(0, 5), 0);
    cpu.write8(cia_reg(1, 6), 7);
    cpu.write8(cia_reg(1, 7), 0);
    cpu.write8(cia_reg(0, 14), 1);
    cpu.write8(cia_reg(1, 15), 9);
    clock_lo = 1007;
    expect("CIA armed for host Wait", m68k_cia_armed(ctx), 1);
    expect("CIA next microseconds rounded up", m68k_cia_next_us(ctx), 2);
    poll(cpu, 0x800, 1024);
    expect("CIA not due one E tick early", cpu.ipl, 0);
    clock_lo = 1008;
    poll(cpu, 0x800, 1);
    expect("poll cadence respected", cpu.ipl, 0);
    cpu.d0 = 1;
    expect("mask armed CIA-A timer", ciaa_AbleICR(ctx, &cpu), 1);
    cpu.d0 = 2;
    expect("mask armed CIA-B timer", ciab_AbleICR(ctx, &cpu), 2);
    cpu.write8(cia_reg(0, 13), 0x81);
    expect("CIA ICR write does not unmask armed timer", m68k_cia_armed(ctx), 0);
    poll(cpu, 0x800, 1024);
    expect("masked due timers do not raise IPL", cpu.ipl, 0);
    cpu.d0 = 0x81;
    expect("unmask armed CIA-A timer", ciaa_AbleICR(ctx, &cpu), 0);
    cpu.d0 = 0x82;
    expect("unmask armed CIA-B timer", ciab_AbleICR(ctx, &cpu), 0);
    ctx->irq_stack_top = 0x5000;
    poll(cpu, 0x800, 1, true);
    expect("CIA level after engine poll", cpu.ipl, 6);
    expect("user IRQ stack", cpu.isp, 0x5000);
    expect("CIA simultaneous timers: A code first", m68k_read32(ctx, M68KEMU_CIA_CODE), 0x123ABC);
    expect("CIA-A vector data", m68k_read32(ctx, M68KEMU_CIA_DATA), 0xABC123);
    expect("CIA-A uses the default stub", enter_vector(cpu, 30, M68KEMU_CIA_STUB), M68KEMU_CIA_STUB);
    poll(cpu, M68KEMU_CIA_STUB, 1024);
    expect("CIA stub entry drops IPL", cpu.ipl, 0);
    expect("CIA clock poll preserves cells on stub entry", m68k_read32(ctx, M68KEMU_CIA_CODE), 0x123ABC);
    poll(cpu, 0x800, 1024);
    expect("CIA simultaneous timers: B code second", m68k_read32(ctx, M68KEMU_CIA_CODE), 0x456DEF);
    expect("CIA-B vector data", m68k_read32(ctx, M68KEMU_CIA_DATA), 0xDEF456);
    expect("CIA-B one-shot clears start", cpu.read8(cia_reg(1, 15)), 8);
    expect("CIA-B ICR while IRQ pending", cpu.read8(cia_reg(1, 13)), 0);
    expect("CIA-B uses the default stub", enter_vector(cpu, 30, M68KEMU_CIA_STUB), M68KEMU_CIA_STUB);
    poll(cpu, M68KEMU_CIA_STUB, 1);
    expect("CIA-B stub entry drops IPL", cpu.ipl, 0);

    clock_lo = 15186;
    expect("VBlank not due one E tick before 50 Hz deadline", m68k_vbl_due(ctx), 0);
    clock_lo = 15187;
    ctx->disable = 1;
    poll(cpu, 0x800, 1024);
    expect("Disable prevents CPU interrupt delivery", cpu.ipl, 0);
    expect("VBlank is latched during Disable", cpu.read16(0xDFF01E), INTF_VERTB);
    ctx->disable = 0;
    poll(cpu, 0x800, 1024);
    expect("due VBlank delivered before overdue CIA", cpu.ipl, 3);
    expect("VBlank uses the default stub", enter_vector(cpu, 27, M68KEMU_VBL_STUB), M68KEMU_VBL_STUB);
    poll(cpu, M68KEMU_VBL_STUB, 1);
    expect("VBlank stub entry leaves the request asserted", cpu.ipl, 3);
    expect("VBlank server can read the pending bit", cpu.read16(0xDFF01E), INTF_VERTB);
    cpu.write16(0xDFF09C, INTF_VERTB);
    poll(cpu, 0x800, 1);
    expect("INTREQ acknowledgement drops VBlank IPL", cpu.ipl, 0);
    poll(cpu, 0x800, 1024);
    expect("overdue CIA after VBlank stub", cpu.ipl, 6);
    expect("overdue repeating CIA restarts from current time", m68k_cia_next_us(ctx), 12);
    cpu.d0 = 0;
    cpu.a1 = 0x400;
    expect("RemICRVector CIA-A timer A", ciaa_RemICRVector(ctx, &cpu), 0);
    expect("no CIA timer armed", m68k_cia_armed(ctx), 0);
    expect("no CIA timer deadline", m68k_cia_next_us(ctx), 0xFFFFFFFFu);
    cpu.d0 = 5;
    expect("RemIntServer", thunk_exec_RemIntServer(ctx, &cpu), 0);
    expect("RemIntServer masks VBlank", cpu.read16(0xDFF01C), INTF_INTEN);
    clock_lo += clock_frequency / 50;
    poll(cpu, 0x800, 1024);
    expect("VBlank can latch without a server", cpu.read16(0xDFF01E), INTF_VERTB);
}
#endif

#ifdef TEST_CIA_ICR
static ULONG cia_wait_deadline(M68KEmuContext *ctx)
{
#ifdef CHIPSET_EXEC_IRQ
    return m68k_cia_next_us(ctx, 0);
#else
    return m68k_cia_next_us(ctx);
#endif
}

static void test_cia_icr()
{
    constexpr ULONG intena = 0xDFF09A, intreq = 0xDFF09C, intreqr = 0xDFF01E;
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(0x10000);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    AROSMoira cpu(ctx.get());
    clock_lo = 1000;
    m68k_chipset_start(ctx.get());
    install_default_irq_vectors(ctx.get());
    auto write = [&](int chip, int reg, UBYTE val) { cpu.write8(cia_reg(chip, reg), val); };
    auto read_cia = [&](int chip, int reg) { return cpu.read8(cia_reg(chip, reg)); };
    auto run = [&] { poll(cpu, 0x800, 1024); return cpu.ipl; };

    expect("reset Timer A is stopped at ffff", read_cia(0, 4), 0xFF);
    write(0, 4, 3);
    write(0, 5, 0);
    write(0, 14, 1);
    ++clock_lo;
    expect("Timer A decrements while started", read_cia(0, 4), 2);
    write(0, 14, 0);
    clock_lo += 20;
    expect("Timer A holds its count while stopped", read_cia(0, 4), 2);
    write(0, 14, 1);
    clock_lo += 2;
    expect("Timer A resumes to zero", read_cia(0, 4), 0);
    expect("zero precedes underflow", read_cia(0, 13), 0);
    ++clock_lo;
    expect("masked raw underflow sets no IPL", run(), 0);
    expect("masked underflow is present in SetICR", ciaa_SetICR(ctx.get(), &cpu), 1);
    write(0, 13, 0x81);
    expect("enabling a pending source asserts PORTS", cpu.read16(intreqr), INTF_PORTS);
    cpu.write16(intreq, INTF_PORTS);
    expect("active CIA line reasserts after Paula ack", cpu.read16(intreqr), INTF_PORTS);
    expect("AbleICR sees the hardware mask", ciaa_AbleICR(ctx.get(), &cpu), 1);
    write(0, 13, 1);
    expect("ICR returns status and summary", read_cia(0, 13), 0x81);
    expect("ICR read clears status and summary", read_cia(0, 13), 0);
    expect("CIA read leaves Paula request latched", cpu.read16(intreqr), INTF_PORTS);
    cpu.write16(intreq, INTF_PORTS);
    expect("ack after ICR read clears request", cpu.read16(intreqr), 0);
    expect("AbleICR sees the hardware mask clear", ciaa_AbleICR(ctx.get(), &cpu), 0);
    expect("continuous timer reloaded its latch", read_cia(0, 4), 3);
    write(0, 4, 7);
    write(0, 5, 0);
    expect("running timer latch write preserves count", read_cia(0, 4), 3);
    write(0, 14, 0x11);
    expect("force load copies the new latch", read_cia(0, 4), 7);
    expect("force load bit reads as zero", read_cia(0, 14), 1);
    write(0, 14, 0);

    write(1, 6, 0);
    write(1, 7, 0);
    write(1, 15, 9);
    ++clock_lo;
    expect("one-shot stops without a vector", read_cia(1, 15), 8);
    expect("zero latch underflows after one tick", read_cia(1, 13), 2);
    clock_lo += 4;
    expect("one-shot does not fire twice", read_cia(1, 13), 0);

    cpu.d0 = 0x82;
    expect("ciab SetICR initially clear", ciab_SetICR(ctx.get(), &cpu), 0);
    cpu.d0 = 0;
    expect("ciaa SetICR uses a separate chip", ciaa_SetICR(ctx.get(), &cpu), 0);
    expect("ciab SetICR sees software pending", ciab_SetICR(ctx.get(), &cpu), 2);
    cpu.d0 = 2;
    expect("ciab SetICR clear returns old flags", ciab_SetICR(ctx.get(), &cpu), 2);
    expect("ciab SetICR clear reaches ICR", read_cia(1, 13), 0);

    m68k_write32(ctx.get(), 0x400 + 14, 0xA1);
    m68k_write32(ctx.get(), 0x400 + 18, 0x8A4);
    m68k_write32(ctx.get(), 0x420 + 14, 0xB1);
    m68k_write32(ctx.get(), 0x420 + 18, 0x8B4);
    cpu.d0 = 0;
    cpu.a1 = 0x400;
    expect("install CIA-A timer A server", ciaa_AddICRVector(ctx.get(), &cpu), 0);
    cpu.d0 = 1;
    cpu.a1 = 0x420;
    expect("install CIA-B timer B server", ciab_AddICRVector(ctx.get(), &cpu), 0);
    write(0, 14, 0x19);
    write(1, 6, 7);
    write(1, 7, 0);
    write(1, 15, 0x19);
    clock_lo += 7;
    expect("host Wait deadline is one PAL tick away", cia_wait_deadline(ctx.get()), 2);
    ++clock_lo;
    ctx->disable = 1;
    expect("Disable gates delivery while CIA timers expire", run(), 0);
    cpu.write16(intena, INTF_SETCLR | INTF_AUD0);
    cpu.write16(intreq, INTF_SETCLR | INTF_AUD0);
    expect("both CIAs and audio are latched", cpu.read16(intreqr), INTF_PORTS | INTF_AUD0 | INTF_EXTER);
    ctx->disable = 0;
    expect("CIA-B precedes Paula audio", run(), 6);
    expect("guest level 6 vector stays installed", enter_vector(cpu, 30, 0x900), 0x900);
    expect("guest vector leaves EXTER pending", cpu.read16(intreqr), INTF_PORTS | INTF_AUD0 | INTF_EXTER);
    expect("default CIA-B entry", start_irq(cpu, 6), 1);
    expect("default CIA-B loads its handler", cpu.a5, 0x8B4);
    cpu.d0 = 0;
    expect("SetICR reports CIA-B source to its running handler", ciab_SetICR(ctx.get(), &cpu), 2);
    expect("CIA-B chain ends after its callback", return_irq(cpu, 6, 0), 0);
    expect("SetICR clears executing status after the CIA-B stub", ciab_SetICR(ctx.get(), &cpu), 0);
    expect("Paula audio precedes CIA-A", run(), 4);
    cpu.write16(intreq, INTF_AUD0);
    expect("CIA-A reaches level 2", run(), 2);
    expect("default CIA-A entry", start_irq(cpu, 2), 1);
    expect("default CIA-A loads its own handler", cpu.a5, 0x8A4);
    expect("both CIA requests acknowledged", cpu.read16(intreqr), 0);
    expect("CIA-A chain ends after its callback", return_irq(cpu, 2, 0), 0);
    expect("both one-shot callbacks ran once", run(), 0);

    write(1, 4, 1);
    write(1, 5, 0);
    write(1, 6, 2);
    write(1, 7, 0);
    write(1, 14, 1);
    write(1, 15, 0x49);
    clock_lo += 5;
    expect("Timer B counts two Timer A underflows", read_cia(1, 6), 0);
    expect("cascade Wait deadline follows Timer A", cia_wait_deadline(ctx.get()), 2);
    ++clock_lo;
#ifdef CHIPSET_EXEC_IRQ
    M68KIrqCall call{};
    expect("Wait dispatch selects the due CIA-B vector", m68k_cia_irq_start(ctx.get(), 0), 6);
    expect("Wait dispatch reaches the registered callback", m68k_chipset_irq_next(ctx.get(), 6, 0, &call), 1);
    expect("Wait dispatch uses the registered code", call.code, 0x8B4);
    expect("Wait dispatch uses the registered data", call.data, 0xB1);
    expect("Wait dispatch preserves masked Timer A status", read_cia(1, 13), 1);
    expect("Wait dispatch finishes", m68k_chipset_irq_next(ctx.get(), 6, 0, &call), 0);
#else
    ULONG code = 0, data = 0;
    expect("Wait dispatch selects the due CIA-B vector", m68k_cia_due(ctx.get(), &code, &data), 1);
    expect("Wait dispatch uses the registered code", code, 0x8B4);
    expect("Wait dispatch uses the registered data", data, 0xB1);
    expect("Wait dispatch preserves masked Timer A status", read_cia(1, 13), 1);
    poll(cpu, M68KEMU_CIA_STUB + M68KEMU_CIA_RTE, 1);
#endif
    write(1, 14, 0);

    write(0, 10, 0x12);
    write(0, 9, 0x34);
    clock_lo += clock_frequency;
    expect("TOD high write stops counting", read_cia(0, 9), 0x34);
    write(0, 8, 0xFE);
    expect("TOD high read latches the sample", read_cia(0, 10), 0x12);
    clock_lo += clock_frequency;
    expect("TOD mid uses the high-byte snapshot", read_cia(0, 9), 0x34);
    expect("TOD low uses and releases the snapshot", read_cia(0, 8), 0xFE);
    expect("running TOD rolled into the middle byte", read_cia(0, 9), 0x35);
    expect("running CIA-A TOD adds 50 ticks", read_cia(0, 8), 0x30);

    cpu.d0 = 5;
    cpu.a1 = 0x400;
    expect("install VBlank server", thunk_exec_AddIntServer(ctx.get(), &cpu), 0);
    expect("VBlank still raises level 3", run(), 3);
    expect("VBlank enters its default stub", start_irq(cpu, 3), 1);
    expect("VBlank request stays pending for its stub", cpu.read16(intreqr), INTF_VERTB);
    expect("VBlank chain finishes", return_irq(cpu, 3, 0), 0);
    expect("VBlank ack clears delivery", run(), 0);

    /* One-shot timers start on the high byte write, with START clear. */
    write(1, 15, 0x08);
    read_cia(1, 13);
    write(1, 6, 5);
    expect("a one-shot TBLO write does not start timer B", read_cia(1, 15), 0x08);
    write(1, 7, 0);
    expect("a one-shot TBHI write starts timer B", read_cia(1, 15), 0x09);
    expect("TBHI loads the latch into timer B", read_cia(1, 6), 5);
    clock_lo += 6;
    expect("the started one-shot timer B underflows", read_cia(1, 13) & 0x02, 0x02);
    expect("timer B clears START after its one shot", read_cia(1, 15), 0x08);
    write(1, 14, 0x08);
    read_cia(1, 13);
    write(1, 4, 3);
    write(1, 5, 0);
    expect("a one-shot TAHI write starts timer A", read_cia(1, 14), 0x09);
    clock_lo += 4;
    expect("the started one-shot timer A underflows", read_cia(1, 13) & 0x01, 0x01);
    expect("timer A clears START after its one shot", read_cia(1, 14), 0x08);
    write(1, 14, 0);
    write(1, 15, 0);
#ifdef CHIPSET_EXEC_IRQ
    m68k_chipset_close(ctx.get());
#else
    m68k_vbl_close(ctx.get());
#endif
}
#endif

static void test_custom_irq(AROSMoira &cpu, AROSMoira &other)
{
    constexpr ULONG intena = 0xDFF09A, intreq = 0xDFF09C;
    constexpr ULONG intenar = 0xDFF01C, intreqr = 0xDFF01E;
    constexpr UWORD sources = INTF_SOFTINT | INTF_PORTS | INTF_COPER | INTF_AUD0 | INTF_DSKSYNC | INTF_EXTER;
    const struct { UWORD bit; unsigned level; } priorities[] = {
        { INTF_INTEN, 6 }, { INTF_EXTER, 6 }, { INTF_DSKSYNC, 5 }, { INTF_AUD0, 4 },
        { INTF_COPER, 3 }, { INTF_PORTS, 2 }, { INTF_SOFTINT, 1 }
    };

    cpu.write16(intreq, INTF_SETCLR | sources);
    poll(cpu, 0x800, 1);
    expect("masked pending sources remain readable", cpu.read16(intreqr), sources);
    expect("masked sources do not raise IPL", cpu.ipl, 0);
    cpu.write16(intena, INTF_SETCLR | sources);
    poll(cpu, 0x800, 1);
    expect("source enables cannot bypass master mask", cpu.ipl, 0);
    expect("readback excludes the SET/CLR bit", cpu.read16(intenar), sources);
    expect("other context interrupt enables are clear", other.read16(intenar), 0);
    expect("other context interrupt requests are clear", other.read16(intreqr), 0);
    cpu.write16(intena, INTF_SETCLR | INTF_INTEN);
    poll(cpu, 0x800, 1);
    expect("enabling master delivers pending level 6", cpu.ipl, 6);
    cpu.write16(intena, INTF_EXTER);
    poll(cpu, 0x800, 1);
    expect("masking highest source reveals next interrupt", cpu.ipl, 5);
    expect("masked EXTER stays pending", cpu.read16(intreqr), sources);
    cpu.write16(intena, INTF_INTEN);
    poll(cpu, 0x800, 1);
    expect("clearing master lowers IPL", cpu.ipl, 0);
    expect("clearing master preserves enabled sources", cpu.read16(intenar), sources & ~INTF_EXTER);
    cpu.write16(intena, INTF_SETCLR | INTF_INTEN | INTF_EXTER);
    cpu.write16(intreq, INTF_SETCLR | INTF_INTEN);

    for (const auto &source : priorities)
    {
        poll(cpu, 0x800, 1);
        expect("highest unacknowledged level", cpu.ipl, source.level);
        expect("guest autovector is left in place", enter_vector(cpu, 24 + source.level, 0x900), 0x900);
        poll(cpu, 0x900, 1);
        expect("entering a guest vector does not acknowledge the source", cpu.ipl, source.level);
        cpu.write16(intreq, source.bit);
    }
    poll(cpu, 0x800, 1);
    expect("acknowledging last pending bit drops IPL", cpu.ipl, 0);
    expect("all requests cleared", cpu.read16(intreqr), 0);
    expect("acknowledgement leaves enable bits intact", cpu.read16(intenar), INTF_INTEN | sources);

    cpu.write16(intena, 0x7FFF);
    expect("engine byte INTENA write", M68KEmu_EngineWrite(nullptr, &cpu, intena + 1, 1, 0xC0, 0x806), 0);
    expect("odd INTENA byte is mirrored", cpu.read16(intenar), 0x40C0);
    cpu.write8(intena, 0x40);
    expect("even INTENA byte clears both written lanes", cpu.read16(intenar), 0x0080);
    cpu.write16(intena, INTF_SETCLR | INTF_INTEN);
    cpu.write8(intreq, 0x80);
    expect("even INTREQ byte sets AUD0", cpu.read16(intreqr), INTF_AUD0);
    poll(cpu, 0x800, 1);
    expect("byte request raises IPL", cpu.ipl, 4);
    cpu.write8(intreq + 1, 0x04);
    expect("odd byte acknowledgement preserves unrelated requests", cpu.read16(intreqr), INTF_AUD0);
    cpu.write16(intreq, INTF_SETCLR | INTF_AUD3);
    cpu.write8(intreq + 1, 0x04);
    expect("odd INTREQ byte clears the high lane as well", cpu.read16(intreqr), INTF_AUD0);
    cpu.write16(intreq, INTF_AUD0);
    poll(cpu, 0x800, 1);
    expect("cleared byte request lowers IPL", cpu.ipl, 0);
#ifdef CHIPSET_EXEC_IRQ
    expect("idle default IRQ is spurious", enter_vector(cpu, 27, vbl_entry), M68KEMU_RTE_ADDR);
    cpu.write16(intena, INTF_SETCLR | INTF_COPER);
    cpu.write16(intreq, INTF_SETCLR | INTF_COPER);
    expect("an empty COPER chain returns at once", enter_vector(cpu, 27, vbl_entry), M68KEMU_RTE_ADDR);
    expect("an empty COPER chain acknowledges the request", cpu.read16(intreqr) & INTF_COPER, 0);
    /* move.w #$C020,$DFF09A with the level 3 vector still at the stub. */
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    cpu.write16(intena, INTF_SETCLR | INTF_INTEN | INTF_VERTB);
    poll(cpu, 0x800, 1);
    expect("a pending VERTB with no server raises level 3", cpu.ipl, 3);
    expect("an empty VERTB chain keeps the program running", enter_vector(cpu, 27, vbl_entry), M68KEMU_RTE_ADDR);
    expect("an empty VERTB chain acknowledges the request", cpu.read16(intreqr) & INTF_VERTB, 0);
    poll(cpu, 0x800, 1);
    expect("the acknowledged VERTB lowers IPL", cpu.ipl, 0);
    cpu.write16(intena, INTF_SETCLR | INTF_PORTS | INTF_EXTER);
    cpu.write16(intreq, INTF_SETCLR | INTF_PORTS | INTF_EXTER);
    expect("an empty EXTER chain returns at once", enter_vector(cpu, 30, vbl_entry), M68KEMU_RTE_ADDR);
    expect("an empty PORTS chain returns at once", enter_vector(cpu, 26, vbl_entry), M68KEMU_RTE_ADDR);
    expect("empty CIA chains acknowledge their requests", cpu.read16(intreqr) & (INTF_PORTS | INTF_EXTER), 0);
    cpu.write16(intena, INTF_SETCLR | INTF_BLIT);
    cpu.write16(intreq, INTF_SETCLR | INTF_BLIT);
    expect("a vector source with no handler uses the fault path", enter_vector(cpu, 27, vbl_entry), M68KEMU_FAULT_STUB);
    expect("the fault path leaves the request pending", cpu.read16(intreqr) & INTF_BLIT, INTF_BLIT);
    cpu.write16(intreq, INTF_BLIT);
#else
    expect("unused VBlank stub uses existing fault path", enter_vector(cpu, 27, M68KEMU_VBL_STUB), M68KEMU_FAULT_STUB);
    expect("unused CIA stub uses existing fault path", enter_vector(cpu, 30, M68KEMU_CIA_STUB), M68KEMU_FAULT_STUB);
#endif
    cpu.write16(intena, 0x7FFF);
}

static bool vblank_at(M68KEmuContext *ctx, UQUAD now)
{
    clock_hi = static_cast<ULONG>(now >> 32);
    clock_lo = static_cast<ULONG>(now);
    return m68k_vbl_due(ctx);
}

static void test_vblank_pal(M68KEmuContext *ctx)
{
    constexpr UQUAD start = (1ULL << 32) - clock_frequency;
    vblank_at(ctx, start);
    bool on_grid = true;
    for (ULONG frame = 1; frame <= 50; ++frame)
    {
        UQUAD boundary = start + (frame * clock_frequency + 49) / 50;
        on_grid &= !vblank_at(ctx, boundary - 1);
        on_grid &= vblank_at(ctx, boundary);
    }
    expect("PAL VBlank follows each fractional boundary for a full second", on_grid, 1);

    constexpr UQUAD second = start + clock_frequency;
    vblank_at(ctx, second + 15000);
    expect("PAL wait after late VBlank ends at E tick 28376 of the second",
           m68k_chipset_wait_us(ctx, 0, 0), 18856);
    bool due = vblank_at(ctx, second + 75000);
    bool burst = vblank_at(ctx, second + 75000);
    bool early = vblank_at(ctx, second + 85125);
    expect("PAL gap preserves fractional VBlank phase",
           due && !burst && !early && vblank_at(ctx, second + 85126), 1);
}

static void test_vblank_late(M68KEmuContext *ctx)
{
    vblank_at(ctx, 0);
    unsigned ticks = 0;
    for (ULONG us : {23000u, 42000u, 61000u, 80000u})
        ticks += vblank_at(ctx, us);
    expect("late VBlank polls through 80 ms", ticks, 4);

    bool due = vblank_at(ctx, 161000);
    expect("wait after a late VBlank ends at 180 ms",
           m68k_chipset_wait_us(ctx, 0, 0), 19000);
    bool burst = vblank_at(ctx, 161000);
    bool early = vblank_at(ctx, 179999);
    expect("one VBlank after a gap then the next on time",
           due && !burst && !early && vblank_at(ctx, 180000), 1);
}

static void test_vblank_clock()
{
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(0x10000);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    m68k_chipset_start(ctx.get());
    install_default_irq_vectors(ctx.get());
    m68k_write32(ctx.get(), 0x400 + IRQ_IS_CODE, 0x800);
    m68k_chipset_add_int_server(ctx.get(), INTB_VERTB, 0x400);

    test_vblank_pal(ctx.get());
    m68k_vbl_close(ctx.get());
    clock_hz = 1000000;
    test_vblank_late(ctx.get());
    m68k_vbl_close(ctx.get());
    constexpr UQUAD start = (1ULL << 32) - 21000;
    vblank_at(ctx.get(), start);
    bool wrapped = vblank_at(ctx.get(), start + 23000);
    expect("late poll across E clock rollover keeps the previous boundary",
           wrapped && vblank_at(ctx.get(), start + 40000), 1);
    ++clock_hi;
    expect("wait sees a full low-word cycle as overdue", m68k_chipset_wait_us(ctx.get(), 0, 0), 0);
    expect("VBlank sees a full low-word cycle as overdue", m68k_vbl_due(ctx.get()), 1);
    m68k_chipset_close(ctx.get());
    clock_hi = 0;
    clock_hz = clock_frequency;
}

static void test_masked_server(AROSMoira &cpu, UWORD bit, unsigned level)
{
    constexpr ULONG intena = 0xDFF09A, intreq = 0xDFF09C, intreqr = 0xDFF01E;

    cpu.write16(intena, bit);
    cpu.write16(intreq, INTF_SETCLR | bit);
    poll(cpu, 0x900, 1);
    expect("masked request does not raise IPL", cpu.ipl, 0);
    expect("masked request cannot call a server", start_irq(cpu, level), 0);
    expect("masked request stays latched", cpu.read16(intreqr), bit);
    cpu.write16(intena, INTF_SETCLR | bit);
    poll(cpu, 0x900, 1);
    expect("unmasking raises the pending level", cpu.ipl, level);
    expect("unmasking calls the server", start_irq(cpu, level), 1);
    expect("the first server runs after unmasking", cpu.a5, 0x824);
    expect("Z clear ends the chain even with D0 zero", return_irq(cpu, level, 0, 0), 0);
    expect("the claimed request is acknowledged", cpu.read16(intreqr), 0);
    poll(cpu, 0x900, 1);
    expect("no repeated interrupt after unmasking", cpu.ipl, 0);
}

static void test_forced_servers(AROSMoira &cpu, ULONG low, ULONG high, ULONG owner)
{
    constexpr ULONG intena = 0xDFF09A, intreq = 0xDFF09C, intreqr = 0xDFF01E;
    constexpr std::pair<ULONG, unsigned> cases[] = {
        {INTB_PORTS, 2}, {INTB_EXTER, 6}, {INTB_AUD0, 4}
    };

    for (const auto &[source, level] : cases)
    {
        const UWORD bit = 1U << source;
        cpu.write16(intena, bit);  /* PORTS and EXTER start enabled. */
        exec_irq(cpu, 168, source, low);
        expect("AddIntServer enables the source", cpu.read16(0xDFF01C) & bit, bit);
        exec_irq(cpu, 168, source, high);
        cpu.write16(intreq, INTF_SETCLR | bit);
        poll(cpu, 0x900, 1);
        expect("forced request raises its level", cpu.ipl, level);
        expect("forced request starts the chain", start_irq(cpu, level), 1);
        expect("higher priority runs first", cpu.a5, 0x824);
        expect("D1 identifies the forced source", cpu.d1, bit);
        expect("Z set continues even with D0 nonzero", return_irq(cpu, level, 1, 1), 1);
        expect("the lower priority server runs", cpu.a5, 0x804);
        expect("the chain finishes", return_irq(cpu, level, 0), 0);
        expect("the request is acknowledged", cpu.read16(intreqr), 0);

        cpu.sr = 0;
        test_masked_server(cpu, bit, level);
        cpu.sr = 0;
        exec_irq(cpu, 162, source, owner);
        cpu.write16(intreq, INTF_SETCLR | bit);
        expect("the vector takes the request", start_irq(cpu, level), 1);
        expect("the owner precedes both servers", cpu.a5, 0x844);
        expect("the owner bypasses the chain", return_irq(cpu, level, 0), 0);
        exec_irq(cpu, 162, source, 0);
        exec_irq(cpu, 174, source, high);
        exec_irq(cpu, 174, source, low);
        cpu.sr = 0;
    }
}

static void test_wait_audio(AROSMoira &cpu, ULONG source, ULONG server)
{
    auto *ctx = cpu.ctx;
    const UWORD bit = 1U << source;
    constexpr ULONG vbr = 0x1000, slot = vbr + (24 + 4) * 4;
    m68k_write32(ctx, slot, 0x900);
    exec_irq(cpu, 168, source, server);
    cpu.write16(0xDFF09C, INTF_SETCLR | bit);
    expect("no deadline for a program vector", m68k_chipset_wait_us(ctx, vbr, 0), 0xFFFFFFFFu);
    expect("the program owns its level 4 vector", m68k_chipset_wait_irq(ctx, vbr, 0), 0);
    expect("Wait leaves the program vector intact", m68k_read32(ctx, slot), 0x900);
    expect("Wait respects IPL 4", m68k_chipset_wait_irq(ctx, 0, 4), 0);
    expect("the audio request is still pending", cpu.read16(0xDFF01E), bit);

    expect("audio IRQ is due without private audio", m68k_chipset_wait_us(ctx, 0, 0), 0);
    const unsigned level = m68k_chipset_wait_irq(ctx, 0, 0);
    expect("Wait dispatches the audio IRQ", level, 4);
    if (level == 4)
    {
        M68KIrqCall call{};
        expect("Wait calls the audio server", m68k_chipset_irq_next(ctx, level, 0, &call), 1);
        expect("Wait selects the registered code", call.code, 0x824);
        expect("Wait passes the server data", call.data, 0x1200);
        expect("Wait passes the audio bit", call.mask, bit);
        expect("the chain finishes", m68k_chipset_irq_next(ctx, level, 0, &call), 0);
        expect("Wait releases the interrupt level", ctx->chipset.irq_active, 0);
    }
    expect("Wait acknowledges the request", cpu.read16(0xDFF01E), 0);
    expect("Wait cannot dispatch the request twice", m68k_chipset_wait_irq(ctx, 0, 0), 0);
    expect("no audio deadline remains", m68k_chipset_wait_us(ctx, 0, 0), 0xFFFFFFFFu);
    exec_irq(cpu, 174, source, server);
    cpu.write16(0xDFF09C, bit);
}

static void test_exec_irq()
{
    constexpr ULONG intena = 0xDFF09A, intreq = 0xDFF09C, intreqr = 0xDFF01E;
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(0x10000);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    ctx->m68k_sysbase = 0x2000;
    clock_lo = 2000;
    m68k_chipset_start(ctx.get());
    install_default_irq_vectors(ctx.get());
    AROSMoira cpu(ctx.get());

    constexpr ULONG low = 0x400, high = 0x420, peer = 0x440, extra = 0x460;
    auto server = [&](ULONG addr, BYTE priority, ULONG code, ULONG data) {
        memory[addr + 9] = static_cast<UBYTE>(priority);
        m68k_write32(ctx.get(), addr + 14, data);
        m68k_write32(ctx.get(), addr + 18, code);
    };
    server(low, -30, 0x804, 0x1100);
    server(high, 30, 0x824, 0x1200);
    server(peer, 30, 0x844, 0x1300);
    server(extra, 125, 0x864, 0x1400);

    test_forced_servers(cpu, low, high, peer);
    for (ULONG source = INTB_AUD0; source <= INTB_AUD3; ++source)
        test_wait_audio(cpu, source, high);

    expect("SetIntVector starts with no handler", exec_irq(cpu, 162, INTB_AUD0, low), 0);
    expect("replacement returns the previous guest Interrupt", exec_irq(cpu, 162, INTB_AUD0, high), low);
    expect("invalid pointer leaves the current handler in place", exec_irq(cpu, 162, INTB_AUD0, 0xFFFFFFFEu), high);
    cpu.write16(intreq, INTF_SETCLR | INTF_AUD0);
    poll(cpu, 0x900, 1);
    expect("SetIntVector leaves the source masked", cpu.ipl, 0);
    cpu.write16(intena, INTF_SETCLR | INTF_AUD0);
    poll(cpu, 0x900, 1);
    expect("pending audio reaches its hardware level", cpu.ipl, 4);
    expect("guest level 4 autovector stays in control", enter_vector(cpu, 28, 0x900), 0x900);
    expect("guest vector leaves the request pending", cpu.read16(intreqr), INTF_AUD0);
    expect("default vector calls the replacement handler", start_irq(cpu, 4), 1);
    expect("A0 is the Amiga custom base", cpu.a0, M68KEMU_CUSTOM_BASE);
    expect("A1 is the replacement Interrupt data", cpu.a1, 0x1200);
    expect("A5 is the replacement Interrupt code", cpu.a5, 0x824);
    expect("A6 is the guest SysBase", cpu.a6, ctx->m68k_sysbase);
    expect("D1 is the pending and enabled level mask", cpu.d1, INTF_AUD0);
    expect("a sole handler receives an acknowledged request", cpu.read16(intreqr), 0);
    expect("sole handler returns through the stub", return_irq(cpu, 4, 0), 0);
    expect("removing a vector returns its guest Interrupt", exec_irq(cpu, 162, INTB_AUD0, 0), high);
    expect("removing it again returns zero", exec_irq(cpu, 162, INTB_AUD0, 0), 0);
    cpu.write16(intreq, INTF_AUD0);

    exec_irq(cpu, 168, INTB_VERTB, low);
    exec_irq(cpu, 168, INTB_VERTB, high);
    exec_irq(cpu, 168, INTB_VERTB, peer);
    exec_irq(cpu, 168, INTB_VERTB, high);
    expect("AddIntServer enables VBlank", cpu.read16(0xDFF01C) & INTF_VERTB, INTF_VERTB);
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    poll(cpu, 0x900, 1);
    expect("VBlank raises level 3", cpu.ipl, 3);
    expect("VBlank has an Exec chain", start_irq(cpu, 3), 1);
    expect("highest priority is first", cpu.a5, 0x824);
    expect("VBlank stays latched while the chain runs", cpu.read16(intreqr), INTF_VERTB);
    expect("zero result continues the chain", return_irq(cpu, 3, 0), 1);
    expect("equal priority preserves insertion order", cpu.a5, 0x844);
    expect("lower signed priority comes last", return_irq(cpu, 3, 0), 1);
    expect("negative priority handler is selected", cpu.a5, 0x804);
    expect("a duplicate registration did not add a callback", return_irq(cpu, 3, 0), 0);
    expect("Exec acknowledges VBlank at the end", cpu.read16(intreqr), 0);

    /* Exec tests the Z flag after jsr (a5), not D0. */
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    expect("the flag cases start the VBlank chain", start_irq(cpu, 3), 1);
    expect("D0 = 0 with Z clear claims the chain", return_irq(cpu, 3, 0, 0), 0);
    expect("the chain claimed by Z clear is acknowledged", cpu.read16(intreqr), 0);
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    expect("the VBlank chain starts again", start_irq(cpu, 3), 1);
    expect("D0 != 0 with Z set continues the chain", return_irq(cpu, 3, 1, 1), 1);
    expect("the next server follows the Z set return", cpu.a5, 0x844);
    expect("the last server runs after it", return_irq(cpu, 3, 0), 1);
    expect("the chain ends after the last server", return_irq(cpu, 3, 0), 0);

    exec_irq(cpu, 174, INTB_VERTB, extra);
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    expect("removing an unrelated node preserves the chain", start_irq(cpu, 3), 1);
    expect("a non-zero result claims the chain", return_irq(cpu, 3, 1), 0);
    expect("claimed VBlank is acknowledged", cpu.read16(intreqr), 0);
    exec_irq(cpu, 168, INTB_COPER, extra);
    cpu.write16(intreq, INTF_SETCLR | INTF_COPER | INTF_VERTB);
    expect("pending Copper and VBlank share level 3", start_irq(cpu, 3), 1);
    expect("Copper is dispatched first", cpu.a5, 0x864);
    expect("D1 contains both enabled requests", cpu.d1, INTF_COPER | INTF_VERTB);
    expect("claiming Copper leaves a separate VBlank chain", return_irq(cpu, 3, 1), 1);
    expect("VBlank still runs after Copper is claimed", cpu.a5, 0x824);
    expect("claiming VBlank finishes level 3", return_irq(cpu, 3, 1), 0);
    exec_irq(cpu, 174, INTB_COPER, extra);
    cpu.write16(intreq, INTF_COPER | INTF_VERTB);

    exec_irq(cpu, 174, INTB_VERTB, high);
    exec_irq(cpu, 174, INTB_VERTB, low);
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    expect("removing two nodes leaves the third", start_irq(cpu, 3), 1);
    expect("only the unremoved node is called", cpu.a5, 0x844);
    expect("chain ends after the remaining server", return_irq(cpu, 3, 0), 0);
    exec_irq(cpu, 174, INTB_VERTB, peer);
    cpu.write16(intreq, INTF_SETCLR | INTF_VERTB);
    poll(cpu, 0x800, 1);
    expect("removing last VBlank server masks its source", cpu.ipl, 0);
    cpu.write16(intreq, INTF_VERTB);

    for (unsigned chip = 0; chip < 2; chip++)
    {
        const ULONG source = chip ? INTB_EXTER : INTB_PORTS;
        const UWORD bit = 1U << source;
        const unsigned level = chip ? 6 : 2;
        cpu.d0 = 0;
        cpu.a1 = peer;
        if (chip)
            ciab_AddICRVector(ctx.get(), &cpu);
        else
            ciaa_AddICRVector(ctx.get(), &cpu);
        exec_irq(cpu, 168, source, low);
        exec_irq(cpu, 168, source, extra);
        cpu.write8(cia_reg(chip, 4), 0);
        cpu.write8(cia_reg(chip, 5), 0);
        cpu.write8(cia_reg(chip, 14), 9);  /* start one-shot Timer A */
        ++clock_lo;
        poll(cpu, 0x900, 1024);
        expect("CIA one-shot raises its Paula level", cpu.ipl, level);
        expect("CIA line enters the Exec chain", start_irq(cpu, level), 1);
        expect("priority above the CIA resource runs first", cpu.a5, 0x864);
        expect("the resource callback runs next", return_irq(cpu, level, 0), 1);
        expect("the resource supplies its own handler", cpu.a5, 0x844);
        expect("the resource does not claim the Exec chain", return_irq(cpu, level, 1), 1);
        expect("low-priority Exec server runs after CIA", cpu.a5, 0x804);
        expect("low server receives its Interrupt data", cpu.a1, 0x1100);
        expect("CIA level ends after the low server", return_irq(cpu, level, 0), 0);
        expect("CIA Paula request is acknowledged", cpu.read16(intreqr) & bit, 0);
        cpu.write8(cia_reg(chip, 13), 0x82);
        cpu.write8(cia_reg(chip, 6), 0);
        cpu.write8(cia_reg(chip, 7), 0);
        cpu.write8(cia_reg(chip, 15), 9);  /* Timer B with no resource vector */
        ++clock_lo;
        poll(cpu, 0x900, 1024);
        expect("raw CIA request enters the shared chain", start_irq(cpu, level), 1);
        expect("guest server can read raw CIA flags", cpu.read8(cia_reg(chip, 13)), 0x82);
        expect("guest claim ends the raw CIA chain", return_irq(cpu, level, 1), 0);
        expect("ICR read and Paula ack clear the raw request", cpu.read16(intreqr) & bit, 0);

        exec_irq(cpu, 174, source, low);
        exec_irq(cpu, 174, source, extra);
        expect("removing guest servers keeps CIA resource enabled", cpu.read16(0xDFF01C) & bit, bit);
        cpu.write16(intreq, bit);
    }

#ifdef CHIPSET_EXEC_IRQ
    m68k_chipset_close(ctx.get());
#else
    m68k_vbl_close(ctx.get());
#endif
}

static void test_paula(AROSMoira &cpu, AROSMoira &other)
{
    auto *ctx = cpu.ctx;
    audio_memory = ctx->mem;
    cpu.write16(0xDFF096, 0x8001);
    expect("DMACONR retains channel bit before audio attach", cpu.read16(0xDFF002), 1);
    IOAudio holder = {};
    holder.ioa_Request.io_Device = &audio_device;
    holder.ioa_Request.io_Unit = reinterpret_cast<struct Unit *>(1);
    holder.ioa_AllocKey = 0x35;
    m68k_paula_attach(ctx, &holder.ioa_Request);
    cpu.write16(0xDFF0A0, 0xFFE0);
    cpu.write16(0xDFF0A2, 0x0201);
    cpu.write16(0xDFF0A4, 4);
    cpu.write16(0xDFF0A6, 321);
    cpu.write16(0xDFF0A8, 0xFF);
    cpu.write16(0xDFF096, 0xF803);
    expect("DMACONR ignores writes to status and reserved bits", cpu.read16(0xDFF002), 3);
    expect("selected channels are silent with DMAEN clear", audio_events.size(), 0);
    expect("other context DMA is idle", other.read16(0xDFF002), 0);
    cpu.write8(0xDFF096, 0x82);
    expect("even DMACON byte sets DMAEN and other mirrored bits", cpu.read16(0xDFF002), 0x283);
    expect("DMACONR high byte", cpu.read8(0xDFF002), 2);
    expect("DMACONR low byte", cpu.read8(0xDFF003), 0x83);
    expect("DMAEN starts only the allocated channel", audio_events.size(), 1);
    cpu.write16(0xDFF096, 0x8203);
    expect("setting enabled bits again does not restart output", audio_events.size(), 1);
    cpu.write8(0xDFF097, 0x02);
    expect("odd DMACON byte clears DMAEN and AUD1", cpu.read16(0xDFF002), 0x81);
    expect("clearing DMAEN flushes active output", audio_events.size(), 2);
    cpu.write16(0xDFF096, 0x8200);
    expect("restoring DMAEN restarts retained AUD0 selection", audio_events.size(), 3);
    cpu.write16(0xDFF0A2, 0x0223);
    cpu.write16(0xDFF0A4, 3);
    cpu.write16(0xDFF0A6, 400);
    cpu.write16(0xDFF0A8, 7);
    expect("quick period and volume controls skip WaitIO", pervol_waits, 0);
    cpu.write16(0xDFF096, 1);
    expect("clearing AUD0 leaves DMAEN and Copper selected", cpu.read16(0xDFF002), 0x280);
    cpu.write16(0xDFF0A0, 0);
    cpu.write16(0xDFF0A2, 0xFFFF);
    cpu.write16(0xDFF0A4, 2);
    cpu.write16(0xDFF096, 0x8001);
    expect("out-of-range sample leaves the channel selected", cpu.read16(0xDFF002), 0x281);
    expect("out-of-range span emits no additional write", audio_events.size(), 7);
    m68k_paula_free(ctx);
    expect("DMACONR retains control bits after detach", cpu.read16(0xDFF002), 0x281);
    cpu.write16(0xDFF096, 0x07FF);
    expect("DMACON clear while detached", cpu.read16(0xDFF002), 0);
    constexpr ULONG quick = ADIOF_PERVOL | IOF_QUICK;
    const AudioEvent golden[] = {
        {CMD_WRITE,    1, 0x35, ADIOF_PERVOL, 0x200, 8, 321, 64, 1},
        {CMD_FLUSH,    1, 0x35, quick,        0,     0, 321, 64, 0},
        {CMD_WRITE,    1, 0x35, ADIOF_PERVOL, 0x200, 8, 321, 64, 1},
        {CMD_WRITE,    1, 0x35, ADIOF_PERVOL, 0x222, 6, 321, 64, 0},
        {ADCMD_PERVOL, 1, 0x35, quick,        0,     0, 400, 64, 0},
        {ADCMD_PERVOL, 1, 0x35, quick,        0,     0, 400,  7, 0},
        {CMD_FLUSH,    1, 0x35, quick,        0,     0, 400,  7, 0},
        {CMD_FLUSH,    1, 0x35, quick,        0,     0, 400,  7, 0}
    };
    const char *fields[] = {"command", "unit", "key", "flags", "offset", "length",
                            "period", "volume", "cycles"};
    expect("native Paula requests including detach flush", audio_events.size(), std::size(golden));
    for (unsigned i = 0; i < std::size(golden) && i < audio_events.size(); ++i)
        for (unsigned j = 0; j < golden[i].size(); ++j)
        {
            char label[32];
            std::snprintf(label, sizeof(label), "BeginIO event %u %s", i, fields[j]);
            expect(label, audio_events[i][j], golden[i][j]);
        }
}

static void complete_audio(unsigned ch, BYTE error = 0)
{
    expect("native channel has a write to complete", audio_pending[ch] != nullptr, 1);
    if (auto *io = audio_pending[ch])
    {
        io->io_Error = error;
        if (error == ADIOERR_NOALLOCATION)
            io->io_Unit = nullptr;
        audio_pending[ch] = nullptr;
    }
}

static void expect_pcm_write(unsigned index, const AudioEvent &golden)
{
    bool present = index < audio_events.size();
    const AudioEvent actual = present ? audio_events[index] : AudioEvent{};
    expect("PCM write exists", present, 1);
    for (unsigned field = 0; field < golden.size(); ++field)
    {
        char label[32];
        std::snprintf(label, sizeof(label), "PCM write %u field %u", index, field);
        expect(label, actual[field], golden[field]);
    }
}

static void test_register_pcm()
{
    constexpr ULONG dmacon = 0xDFF096, intena = 0xDFF09A, intreqr = 0xDFF01E;
    constexpr UWORD dma_set = 0x8000, dma_master = 0x0200;
    constexpr UWORD dma_aud0 = 1U << 0, dma_aud2 = 1U << 2, dma_aud3 = 1U << 3;
    constexpr ULONG aud0 = 0xDFF0A0, aud2 = 0xDFF0C0, aud3 = 0xDFF0D0;
    constexpr ULONG sample = M68KEMU_HEAP_BASE + 0x20, handler = 0x900;
    constexpr ULONG loop = sample + 0x40, interrupt = 0x400;
    constexpr ULONG audio_bits = INTF_AUD0 | INTF_AUD1 | INTF_AUD2 | INTF_AUD3;
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(M68KEMU_CHIP_END + 0x10000);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    ctx->m68k_sysbase = 0x2000;
    m68k_chipset_start(ctx.get());
    install_default_irq_vectors(ctx.get());
    AROSMoira cpu(ctx.get());

    audio_events.clear();
    audio_memory = ctx->mem;
    audio_async = true;
    audio_busy = true;
    unsigned ports_before_open = allocated_ports;

    auto set_sample = [&](ULONG reg, ULONG addr, UWORD words) {
        cpu.write16(reg, addr >> 16);
        cpu.write16(reg + 2, addr & 0xFFFF);
        cpu.write16(reg + 4, words);
    };
    auto audio_poll = [&] { poll(cpu, handler, 1024); };

    m68k_write32(ctx.get(), interrupt + 14, 0x1234);
    m68k_write32(ctx.get(), interrupt + 18, handler);
    exec_irq(cpu, 162, INTB_AUD0, interrupt);
    cpu.write16(intena, INTF_SETCLR | INTF_AUD0);
    cpu.write16(dmacon, dma_master);
    set_sample(aud2, 0x400, 1);
    cpu.write16(dmacon, dma_set | dma_master | dma_aud2);
    expect("the reserved area below the program chip heap cannot open audio", audio_opens, 0);
    cpu.write16(dmacon, dma_master);
    set_sample(aud2, M68KEMU_CHIP_END - 2, 2);
    cpu.write16(dmacon, dma_set | dma_master | dma_aud2);
    expect("a span crossing the chip ceiling cannot open audio", audio_opens, 0);
    expect("a span crossing the chip ceiling cannot submit a write", audio_events.size(), 0);

    cpu.write16(dmacon, dma_master | dma_aud2);
    set_sample(aud0, sample | 1, 4);
    cpu.write16(aud0 + 6, 321);
    cpu.write16(aud0 + 8, 37);
    cpu.write16(dmacon, dma_set | dma_aud0);
    expect("channel selection with master clear leaves audio closed", audio_opens, 0);
    cpu.write16(dmacon, dma_set | dma_master | dma_aud0);
    expect("register DMA attempts a native allocation", audio_opens, 1);
    expect("failed allocation submits no write", audio_events.size(), 0);
    audio_poll();
    expect("a failed allocation is not retried on each CPU poll", audio_opens, 1);
    expect("failed allocation raises no audio IRQ", cpu.read16(intreqr) & audio_bits, 0);

    audio_busy = false;
    cpu.write16(dmacon, dma_master);
    cpu.write16(dmacon, dma_set | dma_master | dma_aud0);
    expect("a new DMA enable retries the allocation", audio_opens, 2);
    expect("register-driven audio open allocates no user signal port", allocated_ports, ports_before_open);
    expect("native open requests the four Paula channels", audio_open_mask, 0x0F);
    expect("native open does not preempt another allocation", audio_open_priority - ADALLOC_MINPREC, 0);
    expect("AUD0 DMA alone submits one native write", audio_events.size(), 1);
    expect_pcm_write(0, {CMD_WRITE, 1, audio_key, ADIOF_PERVOL, sample, 8, 321, 37, 1});

    cpu.write16(dmacon, dma_set | dma_aud2);
    expect("invalid AUD2 span is refused with native audio already open", audio_events.size(), 1);
    set_sample(aud3, M68KEMU_CHIP_END - 0x20000, 0);
    cpu.write16(aud3 + 6, 500);
    cpu.write16(aud3 + 8, 6);
    cpu.write16(dmacon, dma_set | dma_aud3);
    expect("valid AUD3 submits one additional write", audio_events.size(), 2);
    expect_pcm_write(1, {CMD_WRITE, 8, audio_key, ADIOF_PERVOL, M68KEMU_CHIP_END - 0x20000,
                         0x20000, 500, 6, 1});
    audio_poll();
    expect("active native requests do not raise an early IRQ", cpu.read16(intreqr) & audio_bits, 0);
    expect("the guest wait path polls in-flight PCM", m68k_cia_next_us(ctx.get(), 0), 1000);

    complete_audio(0);
    audio_poll();
    expect("AUD0 completion latches only the AUD0 IRQ", cpu.read16(intreqr) & audio_bits, INTF_AUD0);
    expect("AUD0 completion requests hardware level 4", cpu.ipl, 4);
    audio_poll();
    expect("reload waits for an enabled IRQ to enter its handler", audio_events.size(), 2);
    expect("level 4 enters the installed Exec vector", start_irq(cpu, 4), 1);
    expect("the registered audio handler is selected", cpu.a5, handler);
    expect("the audio handler receives its data", cpu.a1, 0x1234);
    expect("the vector gets the AUD0 request mask", cpu.d1, INTF_AUD0);
    expect("Exec acknowledges the sole audio vector", cpu.read16(intreqr) & audio_bits, 0);
    cpu.write16(aud0, loop >> 16);
    audio_poll();
    expect("reload waits while the handler is still running", audio_events.size(), 2);
    cpu.write16(aud0 + 2, loop & 0xFFFF);
    cpu.write16(aud0 + 4, 3);
    cpu.write16(aud0 + 6, 400);
    cpu.write16(aud0 + 8, 12);
    expect("handler writes only update the reload registers", audio_events.size(), 2);
    expect("the audio handler returns through Exec", return_irq(cpu, 4, 0), 0);
    cpu.sr = 0;
    audio_poll();
    expect("reload submits one new write", audio_events.size(), 3);
    expect_pcm_write(2, {CMD_WRITE, 1, audio_key, ADIOF_PERVOL, loop, 6, 400, 12, 1});

    complete_audio(3);
    expect("the wait path leaves a masked PCM IRQ pending", m68k_cia_irq_start(ctx.get(), 0), 0);
    expect("masked AUD3 completion still latches INTREQ", cpu.read16(intreqr) & audio_bits, INTF_AUD3);
    expect("masked AUD3 completion does not assert IPL", cpu.ipl, 0);
    complete_audio(0);
    expect("the wait path dispatches an audio completion", m68k_cia_irq_start(ctx.get(), 0), 4);
    struct M68KIrqCall call = {};
    expect("the wait path calls the same Exec vector", m68k_chipset_irq_next(ctx.get(), 4, 0, &call), 1);
    expect("the wait path selects the same handler", call.code, handler);
    expect("the wait dispatcher finishes the audio handler", m68k_chipset_irq_next(ctx.get(), 4, 0, &call), 0);
    expect_pcm_write(3, {CMD_WRITE, 8, audio_key, ADIOF_PERVOL, M68KEMU_CHIP_END - 0x20000,
                         0x20000, 500, 6, 1});
    audio_poll();
    expect_pcm_write(4, {CMD_WRITE, 1, audio_key, ADIOF_PERVOL, loop, 6, 400, 12, 1});
    complete_audio(0, ADIOERR_NOALLOCATION);
    audio_poll();
    expect("an errored write does not raise an IRQ", cpu.read16(intreqr) & audio_bits, INTF_AUD3);
    cpu.write16(dmacon, dma_master);
    expect("DMA master clear aborts the pending write", audio_aborts, 1);
    cpu.write16(0xDFF09C, INTF_AUD3);
    audio_poll();
    expect("a stopped channel does not raise a reload IRQ", cpu.read16(intreqr) & audio_bits, 0);
    cpu.write16(dmacon, dma_set | dma_master | dma_aud0);
    expect("restart replaces the lost allocation", audio_opens, 3);
    m68k_paula_free(ctx.get());
    expect("teardown drains all remaining writes", audio_aborts, 3);
    expect("each owned allocation closes once", audio_closes, 2);

    audio_async = false;
    m68k_chipset_close(ctx.get());
}

static void test_paula_restart(BYTE error, bool clear_first, bool stolen)
{
    constexpr ULONG dmacon = 0xDFF096, dmaconr = 0xDFF002, intreqr = 0xDFF01E;
    constexpr ULONG sample = M68KEMU_HEAP_BASE;
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(M68KEMU_CHIP_END);
    ctx->mem = audio_memory = memory.data();
    ctx->mem_size = memory.size();
    m68k_chipset_start(ctx.get());
    AROSMoira cpu(ctx.get());
    audio_async = true;
    cpu.write16(0xDFF0A0, sample >> 16);
    cpu.write16(0xDFF0A2, sample & 0xFFFF);
    cpu.write16(0xDFF0A4, 4);
    const UWORD idle = cpu.read16(dmaconr);
    cpu.write16(dmacon, 0x8001);
    const unsigned opens = audio_opens;
    audio_events.clear();
    audio_stolen = stolen;
    complete_audio(0, error);
    poll(cpu, 0, 1024);
    poll(cpu, 0, 1024);
    expect("failed AUD0 stops without an IRQ or retry",
           !(cpu.read16(intreqr) & INTF_AUD0) && cpu.read16(dmaconr) == idle &&
           audio_events.empty() && audio_opens == opens, 1);

    if (clear_first)
        cpu.write16(dmacon, 1);
    cpu.write16(dmacon, 0x8001);
    unsigned writes = 0;
    ULONG key = 0;
    for (const auto &event : audio_events)
        if (event[0] == CMD_WRITE)
        {
            ++writes;
            key = event[2];
        }
    expect("AUD0 restarts once with the current allocation",
           writes == 1 && audio_pending[0] && key == audio_key &&
           audio_opens == opens + stolen && !(cpu.read16(intreqr) & INTF_AUD0), 1);
    complete_audio(0);
    poll(cpu, 0, 1024);
    expect("the restarted write raises AUD0", cpu.read16(intreqr) & INTF_AUD0, INTF_AUD0);
    m68k_paula_free(ctx.get());
    m68k_chipset_close(ctx.get());
    audio_stolen = audio_async = false;
}

#ifdef TEST_PAULA_WAITIO
static void run_delayed_audio_case(struct M68KEmuContext *ctx, DelayedAudioOp op,
                                   const char *label, void (*operation)(struct M68KEmuContext *),
                                   bool guest_may_run = true)
{
    DelayedAudioReply reply{};
    reply.op = op;
    delayed_audio = &reply;
    struct Task other_task{};
    auto *waiting_task = FindTask(NULL);
    std::thread device([&] {
        std::unique_lock lock(reply.lock);
        if (!reply.changed.wait_for(lock, audio_timeout, [&] { return reply.waiting || reply.timed_out; }) ||
            !reply.waiting)
            return;

        /* The native device gets to this request only after WaitIO starts.
           Give a second guest task a turn while the first one sleeps. */
        if (!ctx->gil.owner && !ctx->gil.depth)
        {
            m68kemu_host_task = &other_task;
            m68k_gil_obtain(ctx);
            constexpr UWORD set_vertb = INTF_SETCLR | INTF_VERTB;
            m68k_chipset_write16(ctx, 0x09A, set_vertb);
            reply.guest_ran = (m68k_chipset_read16(ctx, 0x01C) & INTF_VERTB) != 0;
            m68k_chipset_write16(ctx, 0x09A, INTF_VERTB);
            m68k_gil_release(ctx);
            m68kemu_host_task = waiting_task;
        }

        auto *io = reply.waiting;
        for (auto &pending : audio_pending)
            if (pending == io)
                pending = nullptr;
        auto *port = io->io_Message.mn_ReplyPort;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        reply.replied = true;
        if ((port->mp_Flags & PF_ACTION) == PA_SIGNAL && port->mp_SigTask == waiting_task)
            reply.signal = 1UL << port->mp_SigBit;
        reply.changed.notify_one();
    });
    operation(ctx);
    device.join();
    delayed_audio = nullptr;

    expect("native device posted the delayed reply", reply.replied, 1);
    expect(label, reply.timed_out, 0);
    expect("reply wakes the current waiter on the private bit", reply.signal, SIGF_M68KEMU);
    expect(guest_may_run ? "another 68k task executes while WaitIO blocks" :
           "no other 68k task runs while the lock must stay", reply.guest_ran, guest_may_run);
    expect("the original task owns the GIL after WaitIO", ctx->gil.owner == waiting_task, 1);
    expect("the original GIL nesting depth is restored", ctx->gil.depth, 2);
}

static void test_delayed_paula_reply()
{
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(M68KEMU_CHIP_END);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    audio_memory = ctx->mem;
    audio_async = true;
    constexpr ULONG sample = M68KEMU_HEAP_BASE;
    const unsigned ports_before = allocated_ports;

    m68k_gil_obtain(ctx.get());
    m68k_chipset_write16(ctx.get(), 0x0A0, sample >> 16);
    m68k_chipset_write16(ctx.get(), 0x0A2, sample & 0xFFFF);
    m68k_chipset_write16(ctx.get(), 0x0A4, 4);
    m68k_chipset_write16(ctx.get(), 0x096, 0x8201);
    auto *io = audio_pending[0];
    expect("Paula submitted the write before handing off to another task", io != nullptr, 1);
    if (!io)
        std::abort();
    auto *port = io->io_Message.mn_ReplyPort;
    expect("Paula's queue has no owner between operations", port->mp_SigTask == nullptr, 1);
    m68k_gil_release(ctx.get());

    struct Task reclaimer{};
    reclaimer.tc_SigAlloc = 0xFFFFFFFFu;
    m68kemu_host_task = &reclaimer;
    m68k_gil_obtain(ctx.get());
    m68k_gil_obtain(ctx.get());
    auto stop = +[](struct M68KEmuContext *c) { m68k_chipset_write16(c, 0x096, 1); };
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::abort_write,
                           "aborted Paula write completes before timeout", stop);
    expect("reclaim leaves the reply port task-neutral", port->mp_SigTask == nullptr, 1);
    expect("the reclaimed write is idle", io->io_Message.mn_Node.ln_Type, 0);

    m68k_chipset_write16(ctx.get(), 0x096, 0x8001);
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::flush,
                           "queued Paula flush completes before timeout", stop);

    /* A CIA-B replay writes AUD0VOL from its level 6 handler. The native
       request completes, but a second task queued on the lock must not run
       until the RTE. The same holds under Forbid() and Disable(). */
    m68k_chipset_write16(ctx.get(), 0x096, 0x8001);
    expect("AUD0 plays again before the handler cases", io->io_Message.mn_Node.ln_Type != 0, 1);
    static UWORD volume = 10;
    auto set_volume = +[](struct M68KEmuContext *c) { m68k_chipset_write16(c, 0x0A8, ++volume); };
    ctx->chipset.irq_active = 1U << 6;
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::pervol,
                           "AUD0VOL from a level 6 handler completes before timeout", set_volume, false);
    ctx->chipset.intena = INTF_INTEN | INTF_VERTB;
    ctx->chipset.intreq = INTF_VERTB;
    expect("a level 6 handler keeps level 3 from starting", m68k_chipset_poll_irq(ctx.get(), FALSE, 0x2000), 0);
    ctx->chipset.irq_active = 1U << 3;
    expect("a level 3 handler keeps level 3 from starting again", m68k_chipset_poll_irq(ctx.get(), FALSE, 0x2000), 0);
    ctx->chipset.irq_active = 1U << 2;
    expect("a level 2 handler lets level 3 in", m68k_chipset_poll_irq(ctx.get(), FALSE, 0x2000), 3);
    ctx->chipset.intena = ctx->chipset.intreq = 0;
    ctx->chipset.irq_active = 0;
    ctx->forbid = 1;
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::pervol,
                           "AUD0VOL under Forbid completes before timeout", set_volume, false);
    ctx->forbid = 0;
    ctx->disable = 1;
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::pervol,
                           "AUD0VOL under Disable completes before timeout", set_volume, false);
    ctx->disable = 0;
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::pervol,
                           "AUD0VOL after the RTE completes before timeout", set_volume);
    m68k_chipset_write16(ctx.get(), 0x096, 1);
    run_delayed_audio_case(ctx.get(), DelayedAudioOp::close,
                           "Paula device close completes before timeout", m68k_paula_free);
    expect("the full signal allocation is unchanged", reclaimer.tc_SigAlloc, 0xFFFFFFFFu);
    expect("Paula allocated no signal port", allocated_ports, ports_before);
    m68k_gil_release(ctx.get());
    m68k_gil_release(ctx.get());
    m68kemu_host_task = &test_task;
    audio_async = false;
}
#endif

#ifdef CHIPSET_CONTROL_REGS
/* Keep the pre-module audio DMA checks on the real register bus. Use
   backing memory past chip RAM so the chip boundary is tested independently. */
static void test_audio_dma_enable()
{
    auto ctx = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(M68KEMU_CHIP_END + 4096);
    ctx->mem = audio_memory = memory.data();
    ctx->mem_size = memory.size();
    IOAudio holder = {};
    holder.ioa_Request.io_Device = &audio_device;
    holder.ioa_Request.io_Unit = reinterpret_cast<struct Unit *>(1);
    holder.ioa_AllocKey = 17;
    AROSMoira cpu(ctx.get());
    constexpr ULONG dmacon = 0xDFF096, dmaconr = 0xDFF002, aud0 = 0xDFF0A0;

    audio_async = track_audio_replies = true;
    m68k_chipset_start(ctx.get());
    expect("chipset starts with master DMA enabled", cpu.read16(dmaconr) & 0x020F, 0x0200);
    cpu.write16(dmacon, 0x05F0);  /* leave unrelated DMA channels clear */
    m68k_paula_attach(ctx.get(), &holder.ioa_Request);
    cpu.write16(aud0 + 2, 0x100);
    cpu.write16(aud0 + 4, 6);
    cpu.write16(dmacon, 0x8001);
    const auto writes = [] {
        unsigned count = 0;
        for (const auto &event : audio_events)
            count += event[0] == CMD_WRITE;
        return count;
    };
    expect("AUD0 starts one buffer with the default master bit", writes(), 1);
    if (!audio_events.empty())
    {
        expect("first buffer length", audio_events.front()[5], 12);
        expect("first buffer cycles", audio_events.front()[8], 1);
        expect("first buffer flags", audio_events.front()[3], ADIOF_PERVOL);
    }
    expect("master DMA and AUD0 are visible", cpu.read16(dmaconr), 0x0201);

    cpu.write16(dmacon, 0x8201);
    expect("a redundant enable does not send a new write", writes(), 1);
    cpu.write16(dmacon, 0x0200);
    expect("clearing master DMA aborts the write", audio_aborts, 1);
    expect("clearing master DMA keeps AUD0 selected", cpu.read16(dmaconr), 1);
    m68k_paula_attach(ctx.get(), &holder.ioa_Request);
    expect("reattach preserves master DMA off", cpu.read16(dmaconr), 1);
    cpu.write16(dmacon, 0x8200);
    expect("reenabling master DMA starts a second write", writes(), 2);
    expect("master DMA and AUD0 are enabled again", cpu.read16(dmaconr), 0x0201);

    cpu.write16(dmacon, 1);
    cpu.write16(aud0, 0x001F);
    cpu.write16(aud0 + 2, 0xFFFC);
    cpu.write16(aud0 + 4, 3);
    const unsigned before = writes();
    cpu.write16(dmacon, 0x8201);
    expect("six-byte write crosses chip RAM end", writes(), before);
    cpu.write16(aud0 + 4, 0);
    expect("zero length means 65536 words and crosses chip RAM end", writes(), before);
    cpu.write16(aud0 + 4, 2);
    expect("four-byte write fits at chip RAM end", writes(), before + 1);
    if (!audio_events.empty())
    {
        expect("repeat buffer length", audio_events.back()[5], 4);
        expect("repeat buffer cycles", audio_events.back()[8], 0);
    }

    m68k_paula_free(ctx.get());
    expect("Paula state is freed", ctx->chipset.paula == nullptr, 1);
    expect("all replies were removed exactly once", bad_audio_unlinks | queued_audio_replies, 0);
    m68k_chipset_close(ctx.get());
}

#endif

int main(int argc, char **argv)
{
#ifdef CHIPSET_CONTROL_REGS
    if (argc == 2 && std::strcmp(argv[1], "dma-enable") == 0)
    {
        test_audio_dma_enable();
        std::printf("%u/%u audio DMA observations matched\n", checks - failures, checks);
        return failures ? EXIT_FAILURE : EXIT_SUCCESS;
    }
#endif
    const bool paula_only = argc == 2 && std::strcmp(argv[1], "paula") == 0;
    auto ctx = std::make_unique<M68KEmuContext>();
    auto other = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(0x10000), other_memory(0x10000);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    other->mem = other_memory.data();
    other->mem_size = other_memory.size();
    AROSMoira cpu(ctx.get()), other_cpu(other.get());
    if (!paula_only)
    {
        test_beam(cpu, other_cpu);
#ifdef CHIPSET_CONTROL_REGS
        test_startup();
        test_adkcon();
#endif
        test_cia_registers(cpu, other_cpu);
        test_custom_irq(cpu, other_cpu);
#ifdef TEST_CIA_ICR
        test_cia_icr();
#else
        test_irq(cpu);
#endif
        test_vblank_clock();
        test_exec_irq();
    }
    test_paula(cpu, other_cpu);
    test_register_pcm();
    test_paula_restart(ADIOERR_NOALLOCATION, false, true);
    test_paula_restart(ADIOERR_NOALLOCATION, true, true);
    test_paula_restart(IOERR_ABORTED, false, false);
    test_paula_restart(IOERR_ABORTED, true, true);
#ifdef TEST_PAULA_WAITIO
    test_delayed_paula_reply();
#endif
    m68k_vbl_close(ctx.get());
    m68k_vbl_close(other.get());
    std::printf("%u/%u chipset observations matched\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
