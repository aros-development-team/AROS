/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Baseline CIA and beam trace plus custom control register checks. The
    runner selects the production code and supplies native I/O, a clock
    and CPU state for the memory callbacks and IRQ poll.
*/
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include <aros/debug.h>
#include <devices/audio.h>
#include <devices/timer.h>
#include <hardware/intbits.h>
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
static ULONG clock_lo;
static constexpr ULONG clock_frequency = 709379;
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

static void record_audio(struct IORequest *io)
{
    auto *audio = reinterpret_cast<struct IOAudio *>(io);
    ULONG offset = audio->ioa_Data ? static_cast<ULONG>(audio->ioa_Data - audio_memory) : 0;
    audio_events.push_back({io->io_Command, static_cast<ULONG>(reinterpret_cast<IPTR>(io->io_Unit)),
        static_cast<ULONG>(audio->ioa_AllocKey), io->io_Flags, offset, audio->ioa_Length,
        audio->ioa_Period, audio->ioa_Volume, audio->ioa_Cycles});
}

struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size)
{
    auto *io = static_cast<struct IORequest *>(std::calloc(1, size));
    if (io) io->io_Message.mn_ReplyPort = port;
    return io;
}
void DeleteIORequest(struct IORequest *io) { std::free(io); }
LONG OpenDevice(CONST_STRPTR, ULONG, struct IORequest *io, ULONG)
{
    io->io_Device = &timer_device;
    return 0;
}
void CloseDevice(struct IORequest *) {}
struct IORequest *CheckIO(struct IORequest *io) { return io; }
void AbortIO(struct IORequest *) { std::abort(); }
void WaitIO(struct IORequest *) {}
void SendIO(struct IORequest *io) { record_audio(io); }
void DoIO(struct IORequest *io) { record_audio(io); }
struct Message *GetMsg(struct MsgPort *) { return nullptr; }
ULONG m68kemu_host_read_eclock(struct Device *device, struct EClockVal *value)
{
    if (device != &timer_device) std::abort();
    value->ev_hi = 0;
    value->ev_lo = clock_lo;
    return clock_frequency;
}

void m68k_low_write_trap(struct M68KEmuContext *, ULONG, const char *) { std::abort(); }
void m68k_planar_touch(struct M68KEmuContext *, ULONG, ULONG) { std::abort(); }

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
    bool nested = false, nested_done = false;

    explicit AROSMoira(M68KEmuContext *context) : ctx(context) {}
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

#include "methods.inc"
};

#include "engine.inc"
#include "irq_stub.inc"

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

static bool return_irq(AROSMoira &cpu, unsigned level, ULONG result)
{
#ifdef CHIPSET_EXEC_IRQ
    cpu.sr = 0x2000 | (level << 8);
    cpu.d0 = result;
    cpu.setPC0(M68KEMU_IRQ_RETURN);
    cpu.stepChipsetIRQ();
    return cpu.getPC0() == M68KEMU_IRQ_CALL;
#else
    (void)result;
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
    expect("POTGOR high", value, 0xFF);
    expect("POTGOR low", cpu.read8(0xDFF017), 0);
    expect("odd custom word offset", cpu.read16(0xDFF017), 0xFF00);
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
    auto read = [&](int chip, int reg) { return cpu.read8(cia_reg(chip, reg)); };
    auto run = [&] { poll(cpu, 0x800, 1024); return cpu.ipl; };

    expect("reset Timer A is stopped at ffff", read(0, 4), 0xFF);
    write(0, 4, 3);
    write(0, 5, 0);
    write(0, 14, 1);
    ++clock_lo;
    expect("Timer A decrements while started", read(0, 4), 2);
    write(0, 14, 0);
    clock_lo += 20;
    expect("Timer A holds its count while stopped", read(0, 4), 2);
    write(0, 14, 1);
    clock_lo += 2;
    expect("Timer A resumes to zero", read(0, 4), 0);
    expect("zero precedes underflow", read(0, 13), 0);
    ++clock_lo;
    expect("masked raw underflow sets no IPL", run(), 0);
    expect("masked underflow is present in SetICR", ciaa_SetICR(ctx.get(), &cpu), 1);
    write(0, 13, 0x81);
    expect("enabling a pending source asserts PORTS", cpu.read16(intreqr), INTF_PORTS);
    cpu.write16(intreq, INTF_PORTS);
    expect("active CIA line reasserts after Paula ack", cpu.read16(intreqr), INTF_PORTS);
    expect("AbleICR sees the hardware mask", ciaa_AbleICR(ctx.get(), &cpu), 1);
    write(0, 13, 1);
    expect("ICR returns status and summary", read(0, 13), 0x81);
    expect("ICR read clears status and summary", read(0, 13), 0);
    expect("CIA read leaves Paula request latched", cpu.read16(intreqr), INTF_PORTS);
    cpu.write16(intreq, INTF_PORTS);
    expect("ack after ICR read clears request", cpu.read16(intreqr), 0);
    expect("AbleICR sees the hardware mask clear", ciaa_AbleICR(ctx.get(), &cpu), 0);
    expect("continuous timer reloaded its latch", read(0, 4), 3);
    write(0, 4, 7);
    write(0, 5, 0);
    expect("running timer latch write preserves count", read(0, 4), 3);
    write(0, 14, 0x11);
    expect("force load copies the new latch", read(0, 4), 7);
    expect("force load bit reads as zero", read(0, 14), 1);
    write(0, 14, 0);

    write(1, 6, 0);
    write(1, 7, 0);
    write(1, 15, 9);
    ++clock_lo;
    expect("one-shot stops without a vector", read(1, 15), 8);
    expect("zero latch underflows after one tick", read(1, 13), 2);
    clock_lo += 4;
    expect("one-shot does not fire twice", read(1, 13), 0);

    cpu.d0 = 0x82;
    expect("ciab SetICR initially clear", ciab_SetICR(ctx.get(), &cpu), 0);
    cpu.d0 = 0;
    expect("ciaa SetICR uses a separate chip", ciaa_SetICR(ctx.get(), &cpu), 0);
    expect("ciab SetICR sees software pending", ciab_SetICR(ctx.get(), &cpu), 2);
    cpu.d0 = 2;
    expect("ciab SetICR clear returns old flags", ciab_SetICR(ctx.get(), &cpu), 2);
    expect("ciab SetICR clear reaches ICR", read(1, 13), 0);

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
    expect("Timer B counts two Timer A underflows", read(1, 6), 0);
    expect("cascade Wait deadline follows Timer A", cia_wait_deadline(ctx.get()), 2);
    ++clock_lo;
#ifdef CHIPSET_EXEC_IRQ
    M68KIrqCall call{};
    expect("Wait dispatch selects the due CIA-B vector", m68k_cia_irq_start(ctx.get(), 0), 6);
    expect("Wait dispatch reaches the registered callback", m68k_chipset_irq_next(ctx.get(), 6, 0, &call), 1);
    expect("Wait dispatch uses the registered code", call.code, 0x8B4);
    expect("Wait dispatch uses the registered data", call.data, 0xB1);
    expect("Wait dispatch preserves masked Timer A status", read(1, 13), 1);
    expect("Wait dispatch finishes", m68k_chipset_irq_next(ctx.get(), 6, 0, &call), 0);
#else
    ULONG code = 0, data = 0;
    expect("Wait dispatch selects the due CIA-B vector", m68k_cia_due(ctx.get(), &code, &data), 1);
    expect("Wait dispatch uses the registered code", code, 0x8B4);
    expect("Wait dispatch uses the registered data", data, 0xB1);
    expect("Wait dispatch preserves masked Timer A status", read(1, 13), 1);
    poll(cpu, M68KEMU_CIA_STUB + M68KEMU_CIA_RTE, 1);
#endif
    write(1, 14, 0);

    write(0, 10, 0x12);
    write(0, 9, 0x34);
    clock_lo += clock_frequency;
    expect("TOD high write stops counting", read(0, 9), 0x34);
    write(0, 8, 0xFE);
    expect("TOD high read latches the sample", read(0, 10), 0x12);
    clock_lo += clock_frequency;
    expect("TOD mid uses the high-byte snapshot", read(0, 9), 0x34);
    expect("TOD low uses and releases the snapshot", read(0, 8), 0xFE);
    expect("running TOD rolled into the middle byte", read(0, 9), 0x35);
    expect("running CIA-A TOD adds 50 ticks", read(0, 8), 0x30);

    cpu.d0 = 5;
    cpu.a1 = 0x400;
    expect("install VBlank server", thunk_exec_AddIntServer(ctx.get(), &cpu), 0);
    expect("VBlank still raises level 3", run(), 3);
    expect("VBlank enters its default stub", start_irq(cpu, 3), 1);
    expect("VBlank request stays pending for its stub", cpu.read16(intreqr), INTF_VERTB);
    expect("VBlank chain finishes", return_irq(cpu, 3, 0), 0);
    expect("VBlank ack clears delivery", run(), 0);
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
    expect("unhandled pending source uses the fault path", enter_vector(cpu, 27, vbl_entry), M68KEMU_FAULT_STUB);
    cpu.write16(intreq, INTF_COPER);
#else
    expect("unused VBlank stub uses existing fault path", enter_vector(cpu, 27, M68KEMU_VBL_STUB), M68KEMU_FAULT_STUB);
    expect("unused CIA stub uses existing fault path", enter_vector(cpu, 30, M68KEMU_CIA_STUB), M68KEMU_FAULT_STUB);
#endif
    cpu.write16(intena, 0x7FFF);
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
    expect("removing last VBlank server masks its source", cpu.read16(0xDFF01C) & INTF_VERTB, 0);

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
    const AudioEvent golden[] = {
        {3,  1, 0x35, 16, 0x200, 8, 321, 64, 1},
        {8,  1, 0x35, 16, 0,     0, 321, 64, 0},
        {3,  1, 0x35, 16, 0x200, 8, 321, 64, 1},
        {3,  1, 0x35, 16, 0x222, 6, 321, 64, 0},
        {12, 1, 0x35, 16, 0,     0, 400, 64, 0},
        {12, 1, 0x35, 16, 0,     0, 400,  7, 0},
        {8,  1, 0x35, 16, 0,     0, 400,  7, 0},
        {8,  1, 0x35, 16, 0,     0, 400,  7, 0}
    };
    expect("native Paula requests including detach flush", audio_events.size(), std::size(golden));
    for (unsigned i = 0; i < std::size(golden) && i < audio_events.size(); ++i)
        for (unsigned j = 0; j < golden[i].size(); ++j)
        {
            char label[32];
            std::snprintf(label, sizeof(label), "audio event %u field %u", i, j);
            expect(label, audio_events[i][j], golden[i][j]);
        }
}

int main()
{
    auto ctx = std::make_unique<M68KEmuContext>();
    auto other = std::make_unique<M68KEmuContext>();
    std::vector<UBYTE> memory(0x10000), other_memory(0x10000);
    ctx->mem = memory.data();
    ctx->mem_size = memory.size();
    other->mem = other_memory.data();
    other->mem_size = other_memory.size();
    AROSMoira cpu(ctx.get()), other_cpu(other.get());
    test_beam(cpu, other_cpu);
    test_cia_registers(cpu, other_cpu);
    test_custom_irq(cpu, other_cpu);
#ifdef TEST_CIA_ICR
    test_cia_icr();
#else
    test_irq(cpu);
#endif
    test_exec_irq();
    test_paula(cpu, other_cpu);
    m68k_vbl_close(ctx.get());
    m68k_vbl_close(other.get());
    std::printf("%u/%u chipset observations matched\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
