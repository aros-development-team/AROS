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
static const char *trace_setting_after_queue;
static LONG dos_error;
static std::string serial_log;
static unsigned checks, failures;
static unsigned trace_reads, trace_reads_at_queue;
static constexpr UWORD blitter_dma = 0x0040;

[[maybe_unused]] static LONG trace_get_var(CONST_STRPTR name, STRPTR buffer, LONG size, ULONG flags)
{
    if (std::strcmp(reinterpret_cast<const char *>(name), "M68KEMU_TRACE_CHIPSET") != 0 || flags != 0)
        std::abort();
    ++trace_reads;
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
#define M68KEMU_HOST_CUSTOM_WBSTARTUP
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
    bool nested = false, nested_done = false, nested_returned = false;
    /* The program's own CPU: the input handler guards let every access through. */
    M68KTaskState task_state = {};
    M68KTaskState *ts = &task_state;
    mutable const char *input_failure = nullptr;

    explicit AROSMoira(M68KEmuContext *context) : ctx(context) {}
    void failInput(const char *reason) const { if (!input_failure) input_failure = reason; }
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

/* Process and DOS substitutes for the extracted launch functions. */
struct Process
{
    struct
    {
        Node tc_Node;
        APTR tc_UserData;
    } pr_Task;
    MsgPort pr_MsgPort;
    BPTR pr_CLI, pr_CES;
};

static Process caller_process;
static Process *current_process = &caller_process;
static Message *queued_message;
static constexpr UBYTE NT_PROCESS = 13;
static constexpr ULONG TAG_IGNORE = 1, TAG_USER = 1UL << 31;
/* dos/dostags.h values. The host stub header carries only the seglist tags. */
static constexpr ULONG NP_Dummy = TAG_USER + 1000;
static constexpr ULONG NP_FreeSeglist = NP_Dummy + 2, NP_Entry = NP_Dummy + 3, NP_Input = NP_Dummy + 4,
                       NP_Output = NP_Dummy + 5, NP_CloseInput = NP_Dummy + 6, NP_CloseOutput = NP_Dummy + 7,
                       NP_Error = NP_Dummy + 8, NP_CloseError = NP_Dummy + 9, NP_CurrentDir = NP_Dummy + 10,
                       NP_Name = NP_Dummy + 12, NP_HomeDir = NP_Dummy + 16, NP_Cli = NP_Dummy + 18,
                       NP_Arguments = NP_Dummy + 21, NP_Synchronous = NP_Dummy + 23, NP_UserData = NP_Dummy + 26;

#undef FindTask
#define FindTask(name) (current_process)

static void PutMsg(MsgPort *port, Message *message)
{
    if (port != &current_process->pr_MsgPort || queued_message || !message)
        std::abort();
    trace_reads_at_queue = trace_reads;
    queued_message = message;
    trace_setting = trace_setting_after_queue;
}

static Process *CreateNewProc(const TagItem *tags)
{
    Process child = {};
    LONG (*entry)() = nullptr;

    for (const TagItem *tag = tags; tag->ti_Tag != TAG_DONE; ++tag)
    {
        if (tag->ti_Tag == NP_Entry)
            entry = reinterpret_cast<LONG (*)()>(tag->ti_Data);
        if (tag->ti_Tag == NP_UserData)
            child.pr_Task.tc_UserData = reinterpret_cast<APTR>(tag->ti_Data);
    }
    if (!entry || !child.pr_Task.tc_UserData)
        std::abort();
    current_process = &child;
    entry();
    current_process = &caller_process;
    return current_process;
}

static BPTR SetProgramDir(BPTR) { return BNULL; }
static BPTR CurrentDir(BPTR) { return BNULL; }
static BPTR DupLock(BPTR lock) { return lock; }
static BPTR Input() { return BNULL; }
static BPTR Output() { return BNULL; }
static void UnLock(BPTR) {}

const M68KThunkEntry m68kemu_thunks_exec[] = {{0, nullptr}};
const M68KThunkEntry m68kemu_thunks_dos[] = {{0, nullptr}};
const M68KThunkEntry m68kemu_thunks_exec_gen[] = {{0, nullptr}};
const M68KThunkEntry m68kemu_thunks_dos_gen[] = {{0, nullptr}};
const ULONG m68kemu_thunks_exec_count = 0, m68kemu_thunks_dos_count = 0;
const ULONG m68kemu_thunks_exec_gen_count = 0, m68kemu_thunks_dos_gen_count = 0;

ULONG M68KEmu_SetupLibBase(M68KEmuContext *, UWORD, const char *, UWORD,
                          const M68KThunkEntry *, ULONG, const M68KThunkEntry *, ULONG)
{
    return 0x400;
}

ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG, ULONG) { std::abort(); }
void M68KEmu_AutoOpenLibs(M68KEmuContext *) {}
ULONG shadow_init_execbase(M68KEmuContext *, ULONG, void *) { return 0; }
void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { std::abort(); }
BPTR m68k_main_home_borrowed(M68KEmuContext *) { return BNULL; }
void m68k_home_done(M68KEmuContext *, BPTR) {}
void m68k_home_caller_set(M68KEmuContext *, BPTR) {}
void m68k_home_caller_done(M68KEmuContext *, BPTR) {}
void m68k_restore_windowptr(M68KEmuContext *) {}

void m68k_wbstartup_done(M68KEmuContext *ctx)
{
    queued_message = nullptr;
    ctx->wb_queued = FALSE;
}

LONG M68KEmu_Execute(M68KEmuContext *ctx)
{
    check("execution enters before WBStartup is queued",
          !ctx->wb_queued && !queued_message);
    m68k_chipset_start(ctx);
    m68k_wbstartup_queue(ctx);
    check("WBStartup is queued after chipset start",
          ctx->wb_queued && queued_message == ctx->wb_startup && queued_message);
    return 17;
}

extern "C" {
#include "regtrace_launch.inc"
}
#undef FindTask

static void test_workbench_launch(ULONG stack_size, bool enabled)
{
    auto ctx = std::make_unique<M68KEmuContext>();
    AROSMoira cpu(ctx.get());
    M68KEmuLibBase base = {};
    Message startup = {};
    UBYTE ram[8] = {};

    ctx->mem = ram;
    ctx->mem_size = sizeof(ram);
    ctx->wb_startup = &startup;
    trace_setting = enabled ? "1" : "0";
    trace_setting_after_queue = enabled ? "0" : "1";
    trace_reads = trace_reads_at_queue = 0;

    check("Workbench launch returns the execution result",
          setup_and_execute(ctx.get(), 0x800, nullptr, 0, stack_size, nullptr, BNULL, &base) == 17);
    check("Workbench launch reads the trace setting before PutMsg", trace_reads_at_queue == 1);
    check("chipset start makes no GetVar call with the message queued",
          trace_reads == trace_reads_at_queue);

    cpu.write8(0xBFE201, 0x39);
    const unsigned reads_after_launch = trace_reads;
    const UWORD initial_dmacon = ctx->chipset.dmacon;
    ctx->chipset.dmacon = 0;
    m68k_chipset_start(ctx.get());
    check("a second start makes no GetVar call", trace_reads == reads_after_launch);
    check("a second start resets DMACON", initial_dmacon && ctx->chipset.dmacon == initial_dmacon);
    cpu.write8(0xBFE201, 0x39);
    m68k_chipset_close(ctx.get());
    expect_log("the pre-queue trace setting controls the report",
               enabled ? "[m68kemu] chipset trace 68k program registers=1\n"
                         "[m68kemu] chipset BFE201 r=0 w=2\n" : "");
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
    test_workbench_launch(0, true);
    test_workbench_launch(0, false);
    test_workbench_launch(4096, true);
    test_workbench_launch(4096, false);
    std::printf("%u/%u chipset register trace checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
