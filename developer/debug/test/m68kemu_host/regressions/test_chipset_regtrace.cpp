/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Capture the chipset histogram emitted by the production bus at close.
*/
#include <aros/debug.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"

static const char *trace_setting;
static LONG dos_error;
static std::string serial_log;
static unsigned checks, failures;
static constexpr UWORD blitter_dma = 0x0040;

[[maybe_unused]] static LONG trace_get_var(CONST_STRPTR name, STRPTR buffer, LONG size, ULONG flags)
{
    if (std::strcmp(reinterpret_cast<const char *>(name), "M68KEMU_TRACE_CHIPSET") != 0 || flags != 0)
        std::abort();
    dos_error = 123;
    if (!trace_setting)
        return -1;
    if (size <= 0)
        std::abort();
    const auto capacity = static_cast<size_t>(size);
    const auto length = ::strnlen(trace_setting, capacity);
    if (length == capacity)
        std::abort();
    std::memcpy(buffer, trace_setting, length + 1);
    return static_cast<LONG>(length);
}

static void serial_print(const char *format, ...) __attribute__((format(printf, 1, 2)));

static void serial_print(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    int length = std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(line))
        std::abort();
    serial_log.append(line, length);
}

#undef GetVar
#define GetVar trace_get_var
#define IoErr() (dos_error)
#define SetIoErr(error) (dos_error = (error))
#undef bug
#define bug serial_print
#define M68KEMU_HOST_WITH_MOIRA
#include "m68kemu_host_stubs.inc"

using u8 = UBYTE;
using u16 = UWORD;
using u32 = ULONG;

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
    bool nested = false, nested_done = false;

    explicit AROSMoira(M68KEmuContext *context) : ctx(context) {}
    u32 getPC0() const { return pc0; }
    void setPC0(u32 pc) { pc0 = pc; }

#include "regtrace_methods.inc"
};

#include "regtrace_engine.inc"

static void check(const char *label, bool passed)
{
    ++checks;
    if (!passed)
    {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", label);
    }
}

static void expect_log(const char *label, const char *expected)
{
    if (serial_log != expected)
        std::fprintf(stderr, "Expected:\n%sActual:\n%s\n", expected, serial_log.c_str());
    check(label, serial_log == expected);
    serial_log.clear();
}

static void test_disabled(const char *setting)
{
    auto ctx = std::make_unique<M68KEmuContext>();
    AROSMoira cpu(ctx.get());

    trace_setting = setting;
    dos_error = 42;
    m68k_chipset_start(ctx.get());
    const UWORD initial_blitter_dma = ctx->chipset.dmacon & blitter_dma;
    check("reading the trace setting preserves IoErr", dos_error == 42);
    cpu.write16(0xDFF096, 0x8002);
    check("DMACON operates with tracing disabled",
          cpu.read16(0xDFF002) == (0x0202 | initial_blitter_dma));
    cpu.write8(0xBFE201, 0x39);
    check("CIA operates with tracing disabled", cpu.read8(0xBFE201) == 0x39);
    m68k_chipset_close(ctx.get());
    expect_log("disabled run is silent", "");
}

static void test_histogram()
{
    auto ctx = std::make_unique<M68KEmuContext>();
    auto other = std::make_unique<M68KEmuContext>();
    AROSMoira cpu(ctx.get()), child(ctx.get()), other_cpu(other.get());
    UBYTE ram[64] = {};
    ULONG value;

    ctx->mem = ram;
    ctx->mem_size = sizeof(ram);
    std::strcpy(ctx->program_name, "register probe");
    std::strcpy(other->program_name, "other probe");
    trace_setting = "1";
    m68k_chipset_start(ctx.get());
    m68k_chipset_start(other.get());
    const UWORD expected_dmacon = 0x0282 | (ctx->chipset.dmacon & blitter_dma);
    trace_setting = nullptr;

    cpu.write16(0xDFF096, 0x8002);
    check("JIT byte write reaches DMACON",
          M68KEmu_EngineWrite(ctx.get(), &child, 0xDFF097, 1, 0x80, 0x1000) == 0);
    check("DMACON byte write still drives both lanes", cpu.read16(0xDFF002) == expected_dmacon);
    check("JIT byte read uses the lower lane",
          M68KEmu_EngineRead(ctx.get(), &child, 0xDFF003, 1, 0x1000, &value) == 0 &&
          value == (expected_dmacon & 0xFFu));
    check("JIT word read still sees DMACON",
          M68KEmu_EngineRead(ctx.get(), &child, 0xDFF002, 2, 0x1000, &value) == 0 &&
          value == expected_dmacon);

    cpu.write8(0xDFF059, 0xA5);
    cpu.write16(0xDFF058, 0x1234);
    check("unimplemented custom register still reads as zero", cpu.read16(0xDFF058) == 0);
    cpu.write8(0xDFF1FF, 0x42);
    check("last custom register still reads as zero", child.read8(0xDFF1FF) == 0);
    cpu.write16(0xDFF200, 1);
    check("access above the custom bank still reads as zero", cpu.read16(0xDFF200) == 0);

    cpu.write8(0xBFE201, 0x42);
    check("CIA-A register value", cpu.read8(0xBFE201) == 0x42);
    check("CIA-A mirror uses the same register", child.read8(0xBFE2A1) == 0x42);
    cpu.write8(0xBFD100, 0x31);
    check("CIA-B mirror uses the same register", child.read8(0xBFD1A0) == 0x31);
    cpu.write8(0xBFE200, 0xFF);
    check("CIA-B odd lane misses the decoder", cpu.read8(0xBFD101) == 0);
    cpu.write8(0x20, 0x16);
    check("ordinary RAM access", cpu.read8(0x20) == 0x16);
    other_cpu.write8(0xBFE201, 0x79);
    expect_log("both programs stay silent while running", "");

    m68k_chipset_close(ctx.get());
    expect_log("program's sorted histogram",
               "[m68kemu] chipset trace register probe registers=6\n"
               "[m68kemu] chipset BFE201 r=2 w=1\n"
               "[m68kemu] chipset DFF002 r=3 w=0\n"
               "[m68kemu] chipset DFF058 r=1 w=2\n"
               "[m68kemu] chipset BFD100 r=1 w=1\n"
               "[m68kemu] chipset DFF096 r=0 w=2\n"
               "[m68kemu] chipset DFF1FE r=1 w=1\n");
    m68k_chipset_close(other.get());
    expect_log("second context has a separate histogram",
               "[m68kemu] chipset trace other probe registers=1\n"
               "[m68kemu] chipset BFE201 r=0 w=1\n");
    m68k_chipset_close(ctx.get());
    expect_log("close reports only once", "");
}

int main()
{
    test_disabled(nullptr);
    test_disabled("0");
    test_disabled("10");
    test_histogram();
    std::printf("%u/%u chipset register trace checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
