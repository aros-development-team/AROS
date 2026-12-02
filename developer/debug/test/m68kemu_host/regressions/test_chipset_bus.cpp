/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Fixed chipset trace derived from AROS master 9a0c82c1. The runner
    selects the production code. Only native I/O, the clock and CPU state
    used by the register callbacks and IRQ poll are simulated here.
*/
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include <aros/debug.h>
#include <devices/audio.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"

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
static unsigned checks;

static void expect(const char *label, ULONG got, ULONG golden)
{
    ++checks;
    std::printf("%s %08x\n", label, got);
    if (got != golden)
    {
        std::fprintf(stderr, "%s: got %08x, master golden %08x\n", label, got, golden);
        std::exit(1);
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
};

struct AROSMoira : MemoryCallbacks
{
    M68KEmuContext *ctx;
    u32 pc0 = 0;
    ULONG d0 = 0, a1 = 0, isp = 0;
    unsigned ipl = 0;
    bool nested = false, nested_done = false;

    explicit AROSMoira(M68KEmuContext *context) : ctx(context) {}
    u32 getPC0() const { return pc0; }
    void setPC0(u32 pc) { pc0 = pc; }
    u16 getSR() const { return 0; }
    ULONG getA(int) const { return a1; }
    void setIPL(unsigned level) { ipl = level; }
    void setISP(ULONG stack) { isp = stack; }

#include "methods.inc"
};

#include "engine.inc"

#define THUNK_D(n) (static_cast<AROSMoira *>(cpu)->d0)
#define THUNK_A(n) (static_cast<AROSMoira *>(cpu)->a1)
#include "thunks.inc"

static void poll(AROSMoira &cpu, ULONG pc, unsigned long icount, bool eng_poll = false)
{
    auto *ctx = cpu.ctx;
#include "irq.inc"
    (void)ctx;  // Used by the generated IRQ poll above.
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
    expect("custom byte writes dropped and no extra ticks", cpu.read16(0xDFF006), 0x000A);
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
    expect("default CIA-A timer A low", cpu.read8(cia_reg(0, 4)), 0xBA);
    expect("default CIA-A timer A high", cpu.read8(cia_reg(0, 5)), 0xFC);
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
}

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
    cpu.a1 = 0x400;
    cpu.d0 = 5;
    expect("AddIntServer", thunk_exec_AddIntServer(ctx, &cpu), 0);
    expect("VBlank stub address cell", m68k_read32(ctx, M68KEMU_VBL_CODE), 0x123ABC);
    expect("VBlank stub data cell", m68k_read32(ctx, M68KEMU_VBL_DATA), 0xABC123);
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
    poll(cpu, M68KEMU_CIA_STUB, 1);
    expect("CIA stub entry drops IPL", cpu.ipl, 0);
    poll(cpu, 0x800, 1024);
    expect("CIA simultaneous timers: B code second", m68k_read32(ctx, M68KEMU_CIA_CODE), 0x456DEF);
    expect("CIA-B vector data", m68k_read32(ctx, M68KEMU_CIA_DATA), 0xDEF456);
    expect("CIA-B one-shot clears start", cpu.read8(cia_reg(1, 15)), 8);
    expect("CIA-B ICR while IRQ pending", cpu.read8(cia_reg(1, 13)), 0);
    poll(cpu, M68KEMU_CIA_STUB, 1);
    expect("CIA-B stub entry drops IPL", cpu.ipl, 0);

    clock_lo = 15186;
    expect("VBlank not due one E tick before 50 Hz deadline", m68k_vbl_due(ctx), 0);
    clock_lo = 15187;
    ctx->disable = 1;
    poll(cpu, 0x800, 1024);
    expect("Disable prevents VBlank and CIA polling", cpu.ipl, 0);
    ctx->disable = 0;
    poll(cpu, 0x800, 1024);
    expect("due VBlank delivered before overdue CIA", cpu.ipl, 3);
    cpu.write16(0xDFF09A, 0xC020);
    cpu.write16(0xDFF09C, 0x0020);
    expect("INTENA readback with VBlank pending", cpu.read16(0xDFF01C), 0);
    expect("INTREQ readback with VBlank pending", cpu.read16(0xDFF01E), 0);
    poll(cpu, 0x800, 1024);
    expect("INTREQ write does not lower IPL", cpu.ipl, 3);
    poll(cpu, M68KEMU_VBL_STUB, 1);
    expect("VBlank stub entry drops IPL", cpu.ipl, 0);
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
}

static void test_paula(AROSMoira &cpu, AROSMoira &other)
{
    auto *ctx = cpu.ctx;
    audio_memory = ctx->mem;
    cpu.write16(0xDFF096, 0x8001);
    expect("DMA enable before audio attach", cpu.read16(0xDFF002), 0);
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
    cpu.write16(0xDFF096, 0x8003);
    expect("DMACONR shows allocated channel without master bit", cpu.read16(0xDFF002), 1);
    expect("other context DMA is idle", other.read16(0xDFF002), 0);
    cpu.write8(0xDFF096, 0);
    cpu.write8(0xDFF097, 1);
    expect("DMACON byte writes ignored", cpu.read16(0xDFF002), 1);
    cpu.write16(0xDFF0A2, 0x0223);
    cpu.write16(0xDFF0A4, 3);
    cpu.write16(0xDFF0A6, 400);
    cpu.write16(0xDFF0A8, 7);
    cpu.write16(0xDFF096, 1);
    expect("DMACONR after clear", cpu.read16(0xDFF002), 0);
    cpu.write16(0xDFF0A0, 0x001F);
    cpu.write16(0xDFF0A2, 0xFFFF);
    cpu.write16(0xDFF0A4, 2);
    cpu.write16(0xDFF096, 0x8201);
    expect("invalid pointer leaves the channel enabled", cpu.read16(0xDFF002), 1);
    expect("invalid pointer emits no additional write", audio_events.size(), 5);
    m68k_paula_free(ctx);
    expect("DMACONR after detach", cpu.read16(0xDFF002), 0);
    const AudioEvent golden[] = {
        {3,  1, 0x35, 16, 0x200, 8, 321, 64, 1},
        {3,  1, 0x35, 16, 0x222, 6, 321, 64, 0},
        {12, 1, 0x35, 16, 0,     0, 400, 64, 0},
        {12, 1, 0x35, 16, 0,     0, 400,  7, 0},
        {8,  1, 0x35, 16, 0,     0, 400,  7, 0},
        {8,  1, 0x35, 16, 0,     0, 400,  7, 0}
    };
    expect("native Paula requests including detach flush", audio_events.size(), std::size(golden));
    for (unsigned i = 0; i < std::size(golden); ++i)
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
    test_irq(cpu);
    test_paula(cpu, other_cpu);
    m68k_vbl_close(ctx.get());
    m68k_vbl_close(other.get());
    std::printf("%u chipset observations matched the master golden trace\n", checks);
}
