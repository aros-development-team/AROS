/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)

    Host-side test: full Moira execution of m68k code.
    Tests the complete path: memory setup → load code → execute → trap → exit.
*/
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#define M68KEMU_HOST_WITH_MOIRA
#include "m68kemu_host_stubs.inc"

/* Stub thunk tables */
const struct M68KThunkEntry m68kemu_thunks_exec[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_exec_count = 0;
const struct M68KThunkEntry m68kemu_thunks_dos[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_dos_count = 0;

extern "C" {
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }
}

/* Include the C sources */
#include "../../rom/m68kemu/m68kemu_memory.c"

/* Include Moira */
#include "../../rom/m68kemu/Moira/Moira/Moira.cpp"
#include "../../rom/m68kemu/Moira/Moira/MoiraDebugger.cpp"

/* Include our Moira subclass */
#include "../../rom/m68kemu/m68kemu_moira.cpp"

#include <cstdio>
#include <array>
#include <cstring>
#include <vector>
static int pass = 0, fail = 0;
#define TEST(n) printf("  %-50s ", n)
#define OK() do { printf("PASS\n"); pass++; } while(0)
#define NG(m) do { printf("FAIL: %s\n", m); fail++; return; } while(0)
#define CHK(c,m) do { if(!(c)) NG(m); } while(0)

void t_exec_moveq_rts()
{
    TEST("Execute MOVEQ #42,D0; RTS");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");

    /* Write m68k code: MOVEQ #42,D0 (0x702A) + RTS (0x4E75) */
    ULONG code_addr = M68KEmu_HeapAlloc(ctx, 4, 0);
    CHK(code_addr, "alloc failed");
    m68k_write16(ctx, code_addr,     0x702A);  /* MOVEQ #42,D0 */
    m68k_write16(ctx, code_addr + 2, 0x4E75);  /* RTS */

    ctx->entry_point  = code_addr;
    ctx->m68k_argptr  = 0;
    ctx->m68k_argsize = 0;
    ctx->m68k_sysbase = 0;

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 42, "expected 42");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_exec_add()
{
    TEST("Execute MOVEQ #10,D0; ADDI.W #32,D0; RTS");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);

    ULONG code_addr = M68KEmu_HeapAlloc(ctx, 8, 0);
    m68k_write16(ctx, code_addr,     0x700A);  /* MOVEQ #10,D0 */
    m68k_write16(ctx, code_addr + 2, 0x0640);  /* ADDI.W #xx,D0 */
    m68k_write16(ctx, code_addr + 4, 0x0020);  /* immediate: 32 */
    m68k_write16(ctx, code_addr + 6, 0x4E75);  /* RTS */

    ctx->entry_point = code_addr;
    ctx->m68k_argptr = ctx->m68k_argsize = ctx->m68k_sysbase = 0;

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 42, "expected 42");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_exec_loop()
{
    TEST("Execute loop: sum 1..10 = 55");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);

    /* D0 = 0 (accumulator), D1 = 10 (counter)
       loop: ADD.W D1,D0; SUBQ.W #1,D1; BNE loop; RTS */
    ULONG a = M68KEmu_HeapAlloc(ctx, 16, 0);
    m68k_write16(ctx, a,      0x7000);  /* MOVEQ #0,D0 */
    m68k_write16(ctx, a + 2,  0x720A);  /* MOVEQ #10,D1 */
    /* loop: */
    m68k_write16(ctx, a + 4,  0xD041);  /* ADD.W D1,D0 */
    m68k_write16(ctx, a + 6,  0x5341);  /* SUBQ.W #1,D1 */
    m68k_write16(ctx, a + 8,  0x66FA);  /* BNE.S loop (-6) */
    m68k_write16(ctx, a + 10, 0x4E75);  /* RTS */

    ctx->entry_point = a;
    ctx->m68k_argptr = ctx->m68k_argsize = ctx->m68k_sysbase = 0;

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 55, "expected 55");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_exec_memory_access()
{
    TEST("Execute: write to memory, read back");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);

    /* Allocate a data area and code area */
    ULONG data = M68KEmu_HeapAlloc(ctx, 4, 0);
    ULONG code = M68KEmu_HeapAlloc(ctx, 16, 0);

    /* LEA data,A0; MOVE.L #0xCAFE,D0; MOVE.L D0,(A0); MOVE.L (A0),D0; RTS */
    m68k_write16(ctx, code,      0x207C);  /* MOVEA.L #imm,A0 */
    m68k_write32(ctx, code + 2,  data);    /* immediate = data addr */
    m68k_write16(ctx, code + 6,  0x203C);  /* MOVE.L #imm,D0 */
    m68k_write32(ctx, code + 8,  0xCAFE);  /* immediate = 0xCAFE */
    m68k_write16(ctx, code + 12, 0x2080);  /* MOVE.L D0,(A0) */
    m68k_write16(ctx, code + 14, 0x2010);  /* MOVE.L (A0),D0 */
    m68k_write16(ctx, code + 16, 0x4E75);  /* RTS */

    ctx->entry_point = code;
    ctx->m68k_argptr = ctx->m68k_argsize = ctx->m68k_sysbase = 0;

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == (LONG)0xCAFE, "expected 0xCAFE");

    M68KEmu_DestroyContext(ctx);
    OK();
}

/* The M68040 containment address is 32 bits. Only $00DFF000-$00DFFFFF
   belongs to custom registers; the page at $01DFF000 is ordinary RAM. */
static std::array<ULONG, 3> beam_state(const M68KEmuContext &ctx)
{
    return {ctx.chipset.beam_v, ctx.chipset.beam_h, ctx.chipset.beam_lof};
}

void t_custom_address_decode()
{
    std::vector<UBYTE> memory(M68KEMU_MEM_SIZE, 0);
    struct M68KEmuContext ctx = {};
    ctx.mem = memory.data();
    ctx.mem_size = memory.size();
    AROSMoira cpu(&ctx);
    cpu.setModel(Model::M68040);
    const ULONG high = 0x01DFF016, outside = 0x02DFF016;
    const auto idle_beam = beam_state(ctx);
    auto check = [](const char *name, bool ok) {
        TEST(name);
        if (ok) { OK(); }
        else { printf("FAIL\n"); fail++; }
    };

    m68k_write16(&ctx, high, 0xA55A);
    m68k_write16(&ctx, 0x01DFFFFE, 0x6C93);
    check("High RAM: byte reads and lanes",
          cpu.read8(high) == 0xA5 && cpu.read8(high + 1) == 0x5A &&
          cpu.read8(0x01DFFFFF) == 0x93 && beam_state(ctx) == idle_beam);
    ctx.chipset.beam_v = ctx.chipset.beam_h = 0;
    check("High RAM: word reads and page end",
          cpu.read16(high) == 0xA55A && cpu.read16(0x01DFFFFE) == 0x6C93 &&
          beam_state(ctx) == idle_beam);
    ctx.chipset.beam_v = ctx.chipset.beam_h = 0;
    cpu.write8(high, 0x12);
    cpu.write8(high + 1, 0x34);
    check("High RAM: byte writes and lanes", m68k_read16(&ctx, high) == 0x1234);
    cpu.write16(high + 0x14, 0x0001); /* same low bits as VPOSW */
    check("High RAM: word write does not touch VPOSW",
          m68k_read16(&ctx, high + 0x14) == 1 && beam_state(ctx) == idle_beam);

    ctx.chipset.beam_v = ctx.chipset.beam_h = 0;
    check("Beyond arena: byte aliases read zero",
          cpu.read8(outside) == 0 && cpu.read8(0xFFDFF016) == 0 &&
          beam_state(ctx) == idle_beam);
    ctx.chipset.beam_v = ctx.chipset.beam_h = 0;
    check("Beyond arena: word aliases read zero",
          cpu.read16(outside) == 0 && cpu.read16(0xFFDFF016) == 0 &&
          beam_state(ctx) == idle_beam);
    ctx.chipset.beam_v = ctx.chipset.beam_h = 0;
    const auto before = memory;
    cpu.write8(outside, 0x56);
    cpu.write8(0xFFDFF017, 0x78);
    cpu.write16(outside + 0x14, 1);
    cpu.write16(0xFFDFF02A, 1);
    check("Beyond arena: writes have no RAM or chip effect",
          std::memcmp(ctx.mem, before.data(), before.size()) == 0 &&
          beam_state(ctx) == idle_beam);

    /* The real custom page must retain its register semantics even though
       these addresses are numerically inside the containment arena. */
    m68k_write16(&ctx, CUSTOM_BASE + 0x16, 0xA55A);
    check("Custom page: POTGOR byte and word reads",
          cpu.read8(CUSTOM_BASE + 0x16) == 0xFF &&
          cpu.read8(CUSTOM_BASE + 0x17) == 0 && cpu.read16(CUSTOM_BASE + 0x16) == 0xFF00);
    cpu.write8(CUSTOM_BASE + 0x16, 0x12);
    cpu.write8(CUSTOM_BASE + 0x17, 0x34);
    cpu.write16(CUSTOM_BASE + 0x16, 0x5678);
    ctx.chipset.beam_v = ctx.chipset.beam_h = 0;
    cpu.write16(CUSTOM_BASE + 0x2A, 1);
    check("Custom page: writes stay on custom registers",
          m68k_read16(&ctx, CUSTOM_BASE + 0x16) == 0xA55A &&
          m68k_read16(&ctx, CUSTOM_BASE + 0x2A) == 0 && ctx.chipset.beam_v == 0x100);
}

void t_exec_high_ram()
{
    TEST("Execute M68040 word write/read in high RAM");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    const ULONG data = 0x01DFF016;
    ULONG code = M68KEmu_HeapAlloc(ctx, 16, 0);
    if (!code) { M68KEmu_DestroyContext(ctx); NG("alloc failed"); }
    /* MOVE.W #$1234,$01DFF016; MOVE.W $01DFF016,D0; RTS */
    const UWORD words[] = {0x33FC, 0x1234, 0x01DF, 0xF016,
                           0x3039, 0x01DF, 0xF016, 0x4E75};
    for (unsigned i = 0; i < sizeof(words)/sizeof(words[0]); i++)
        m68k_write16(ctx, code + i*2, words[i]);
    m68k_write16(ctx, data, 0xA55A);
    ctx->entry_point = code;
    ctx->m68k_argptr = ctx->m68k_argsize = ctx->m68k_sysbase = 0;
    LONG result = M68KEmu_Execute(ctx);
    bool ok = result == 0x1234 && m68k_read16(ctx, data) == 0x1234;
    M68KEmu_DestroyContext(ctx);
    CHK(ok, "high RAM was intercepted as custom registers");
    OK();
}

void t_custom_autovector()
{
    TEST("Pending AUD0 reaches level 4 and is acknowledged once");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");

    const UWORD handler[] = {
        0x5280,                          /* ADDQ.L #1,D0 */
        0x33FC, INTF_AUD0, 0x00DF, 0xF09C, /* MOVE.W #AUD0,INTREQ */
        0x4E73                           /* RTE */
    };
    ULONG vector = M68KEmu_HeapAlloc(ctx, sizeof(handler), 0);
    const UWORD program[] = {
        0x21FC, UWORD(vector >> 16), UWORD(vector), 0x0070, /* MOVE.L #handler,$70.w */
        0x33FC, INTF_SETCLR | INTF_AUD0, 0x00DF, 0xF09C,   /* request while masked */
        0x3239, 0x00DF, 0xF01E,                            /* MOVE.W INTREQR,D1 */
        0x33FC, INTF_SETCLR | INTF_AUD0, 0x00DF, 0xF09A,   /* enable AUD0 */
        0x4E71, 0x4E71,                                    /* allow IPL to be sampled */
        0xD041, 0x4E75                                     /* ADD.W D1,D0; RTS */
    };
    ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(program), 0);
    if (!vector || !code) { M68KEmu_DestroyContext(ctx); NG("alloc failed"); }
    for (unsigned i = 0; i < sizeof(handler) / sizeof(handler[0]); i++)
        m68k_write16(ctx, vector + i * 2, handler[i]);
    for (unsigned i = 0; i < sizeof(program) / sizeof(program[0]); i++)
        m68k_write16(ctx, code + i * 2, program[i]);
    ctx->entry_point = code;

    LONG result = M68KEmu_Execute(ctx);
    UWORD pending = m68k_chipset_read16(ctx, 0x01E);
    M68KEmu_DestroyContext(ctx);
    CHK(result == INTF_AUD0 + 1, "expected pending bit plus one level 4 invocation");
    CHK(!(pending & INTF_AUD0), "RTE left the acknowledged request pending");
    OK();
}

static unsigned qblit_stop_calls;

static IPTR qblit_stop_thunk(M68KEmuContext *ctx, void *cpu)
{
    ++qblit_stop_calls;
    M68KEmu_StopCpu(ctx, cpu);
    return 0;
}

static void t_qblit_stop_return_sr()
{
    TEST("QBlit callback stopped via StopCpu does not export Z=0 return SR");
    M68KEmuLibBase base = {};
    M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    static const M68KThunkEntry manual_dos[] = {
        {144, qblit_stop_thunk}
    };
    /* cb_cont: MOVEQ #1,D0; RTS (Z=0 normal return -> TRUE)
       cb_done: MOVEQ #0,D0; RTS (Z=1 normal return -> FALSE)
       cb_stop: MOVEQ #1,D0; JSR -144(A6); RTS (Z=0 then StopCpu -> FALSE) */
    const UWORD words[] = {
        0x7001, 0x4E75,
        0x7000, 0x4E75,
        0x7001, 0x4EAE, 0xFF70, 0x4E75
    };
    ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(words), 0);
    ULONG dosbase = M68KEmu_SetupLibBase(ctx, 1, "dos.library", 30, manual_dos, 1, nullptr, 0);
    if (!code || !dosbase)
    {
        M68KEmu_DestroyContext(ctx);
        NG("qblit callback setup failed");
    }
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(ctx, code + i * 2, words[i]);
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    m68k_write32(ctx, M68K_VEC_LINEA, M68KEMU_RTE_ADDR);
    ctx->emu_task = FindTask(NULL);
    ctx->running = TRUE;
    ctx->orphan.task = FindTask(NULL);
    ctx->orphan.running = TRUE;

    AROSMoira outer(ctx);
    outer.setModel(Model::M68LC040);
    outer.reset();
    outer.setSR(0x2000);
    outer.setA(7, ctx->stack_top - 64);

    ULONG regs[15] = {};
    regs[14] = dosbase;
    qblit_stop_calls = 0;
    BOOL cont = M68KEmu_CallBlitNode(ctx, &outer, code, regs);
    BOOL done = M68KEmu_CallBlitNode(ctx, &outer, code + 4, regs);
    BOOL stopped = M68KEmu_CallBlitNode(ctx, &outer, code + 8, regs);
    M68KEmu_FreeNestCpus(ctx, &ctx->orphan);
    M68KEmu_DestroyContext(ctx);

    CHK(cont == TRUE, "normal Z=0 QBlit RTS must request continuation");
    CHK(done == FALSE, "normal Z=1 QBlit RTS must stop continuation");
    CHK(qblit_stop_calls == 1 && stopped == FALSE,
        "stopped QBlit callback must not export Z=0 continuation SR");
    OK();
}

static ULONG input_signal_mask;
static unsigned input_wait_calls;

static IPTR input_signal_thunk(M68KEmuContext *ctx, void *cpu)
{
    if (m68k_to_host_or_shadow(ctx, M68KEmu_GetA(cpu, 1)) == FindTask(NULL))
        input_signal_mask |= M68KEmu_GetD(cpu, 0);
    return 0;
}

static IPTR input_wait_thunk(M68KEmuContext *, void *)
{
    ++input_wait_calls;
    return 0;
}

static void t_input_callback()
{
    TEST("Input callback: Signal, new chain, bounded execution");
    M68KEmuLibBase base = {};
    M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    static const M68KThunkEntry gen_exec[] = {
        {318, input_wait_thunk}, {324, input_signal_thunk}
    };
    const UWORD words[] = {
        0x7004, 0x4EAE, 0xFEBC, 0x2008, 0x4E75, /* MOVEQ #4,D0; JSR -324(A6); MOVE.L A0,D0; RTS */
        0x60FE, 0x4E71,                         /* BRA.S to itself; NOP */
        0x4EAE, 0xFEC2, 0x4E75                  /* JSR -318(A6); RTS */
    };
    ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(words), 0);
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 54, nullptr, 0, gen_exec, 2);
    if (!code || !ctx->m68k_sysbase || !M68KEmu_PrepareInputCallback(ctx))
    {
        M68KEmu_DestroyContext(ctx);
        NG("callback setup failed");
    }

    ctx->shadow_map[0].m68k_addr = 0x9800;
    ctx->shadow_map[0].native_ptr = FindTask(NULL);
    ctx->num_shadows = 1;
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(ctx, code + i * 2, words[i]);
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    ULONG regs[15] = {};
    regs[8] = 0x9200;
    regs[9] = 0x9800;
    regs[14] = ctx->m68k_sysbase;
    ULONG result = 0;
    bool complete = M68KEmu_CallInputCallback(ctx, code, regs, &result);
    bool timeout = !M68KEmu_CallInputCallback(ctx, code + 10, regs, &result);
    bool refused = !M68KEmu_CallInputCallback(ctx, code + 14, regs, &result);
    bool retried = M68KEmu_CallInputCallback(ctx, code, regs, &result);
    M68KEmu_FreeInputCallback(ctx);
    M68KEmu_DestroyContext(ctx);
    CHK(complete && retried && result == 0x9200 && input_signal_mask == 4, "A0/A1, Signal or D0 result");
    CHK(timeout && refused && input_wait_calls == 0, "loop or blocking thunk held the callback");
    OK();
}

int main()
{
    printf("m68kemu Moira execution tests\n");
    printf("=============================\n");
    t_exec_moveq_rts();
    t_exec_add();
    t_exec_loop();
    t_exec_memory_access();
    t_custom_address_decode();
    t_exec_high_ram();
    t_custom_autovector();
    t_qblit_stop_return_sr();
    t_input_callback();
    printf("\n%d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
