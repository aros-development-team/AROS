/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)

    Host-side test: full Moira execution of m68k code.
    Tests the complete path: memory setup → load code → execute → trap → exit.
*/
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#define M68KEMU_HOST_WITH_MOIRA
#define M68KEMU_HOST_CUSTOM_INPUT_PUTMSG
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

static const void *input_arena;
static ULONG input_arena_size;

static void release_context_memory(void *ptr, ULONG size)
{
    if (ptr == input_arena && size == input_arena_size)
        input_arena = nullptr;
    std::free(ptr);
}

#undef FreeMem
#define FreeMem(ptr, size) release_context_memory(ptr, size)
#include "../../rom/m68kemu/m68kemu_memory.c"
#undef FreeMem
#define FreeMem(ptr, size) free(ptr)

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

static void t_exec_div_word(AROSMoira &cpu, u32 code, const char *name, u16 op,
                            u32 dividend, u32 divisor, u32 result, u8 ccr, u16 branch)
{
    TEST(name);
    auto *ctx = cpu.ctx;
    /* Vector 5 points at the second division, so the zero divide of the
       first one continues there with the same CCR. */
    m68k_write16(ctx, code, op);           /* DIVU.W or DIVS.W D0,D3 */
    m68k_write16(ctx, code + 2, op | 1);   /* DIVU.W or DIVS.W D1,D3 */
    m68k_write16(ctx, code + 4, branch);   /* Bcc.S +2 */
    cpu.setSR(0x2011);                    /* supervisor, X and C set */
    const u32 sp = ctx->stack_top - 16;
    cpu.setA(7, sp);
    cpu.setD(0, 0);
    cpu.setD(1, divisor);
    cpu.setD(3, dividend);
    cpu.engSetPC(code);

    const bool trapped = cpu.engFallback() && cpu.getPC0() == code + 2 && cpu.getA(7) == sp - 12 &&
        m68k_read16(ctx, sp - 6) == 0x2014 && cpu.getCCR() == 0x11 && cpu.getD(3) == dividend;
    const bool divided = trapped && cpu.engFallback() && cpu.getPC0() == code + 4;
    const u8 mask = (ccr & 2) ? 0x13 : 0x1F; /* N and Z are undefined on overflow. */
    const bool taken = divided && cpu.engFallback() && cpu.getPC0() == code + 8;
    CHK(taken && (cpu.getCCR() & mask) == ccr && cpu.getD(3) == result && !ctx->faulted,
        (!trapped) ? "vector 5 frame, CCR or D3" : "division result, CCR or branch");
    OK();
}

static void t_exec_divisions()
{
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");
    const u32 code = M68KEmu_HeapAlloc(ctx, 12, MEMF_CLEAR);
    CHK(code, "HeapAlloc failed");
    ctx->low_guard = FALSE;
    m68k_write32(ctx, 5 * 4, code + 2);
    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.reset();

    t_exec_div_word(cpu, code, "DIVU.W 1/2 BEQ", 0x86C0, 1, 2, 0x10000, 0x14, 0x6702);
    t_exec_div_word(cpu, code, "DIVS.W 1/2 BEQ", 0x87C0, 1, 2, 0x10000, 0x14, 0x6702);
    t_exec_div_word(cpu, code, "DIVU.W 6/2 BNE", 0x86C0, 6, 2, 3, 0x10, 0x6602);
    t_exec_div_word(cpu, code, "DIVS.W 6/2 BNE", 0x87C0, 6, 2, 3, 0x10, 0x6602);
    t_exec_div_word(cpu, code, "DIVS.W -6/2 BMI", 0x87C0, 0xFFFFFFFA, 2, 0xFFFD, 0x18, 0x6B02);
    t_exec_div_word(cpu, code, "DIVU.W overflow BCC", 0x86C0, 0x20000, 2, 0x20000, 0x12, 0x6402);
    t_exec_div_word(cpu, code, "DIVS.W overflow BCC", 0x87C0, 0x10000, 2, 0x10000, 0x12, 0x6402);
    t_exec_div_word(cpu, code, "DIVS.W most negative by -1 BVS", 0x87C0, 0x80000000, 0xFFFF,
                    0x80000000, 0x12, 0x6902);
    M68KEmu_DestroyContext(ctx);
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
          cpu.read8(CUSTOM_BASE + 0x16) == 0x55 &&
          cpu.read8(CUSTOM_BASE + 0x17) == 0 && cpu.read16(CUSTOM_BASE + 0x16) == 0x5500);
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
        0x7004, 0x4EAE, 0xFEBC,                 /* MOVEQ #4,D0; JSR -324(A6) */
        0x6602, 0x2008, 0x4E75,                 /* BNE.S to RTS; MOVE.L A0,D0; RTS */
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
    bool timeout = !M68KEmu_CallInputCallback(ctx, code + 12, regs, &result);
    bool refused = !M68KEmu_CallInputCallback(ctx, code + 16, regs, &result);
    bool retried = M68KEmu_CallInputCallback(ctx, code, regs, &result);
    M68KEmu_FreeInputCallback(ctx);
    M68KEmu_DestroyContext(ctx);
    CHK(complete && retried && result == 0x9200 && input_signal_mask == 4, "A0/A1, Signal or D0 result");
    CHK(timeout && refused && input_wait_calls == 0, "loop or blocking thunk held the callback");
    OK();
}

static void t_mmu_off()
{
    TEST("PFLUSH and PTEST with translation off");
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");

    /* Each MMU word is followed by MOVE.L Dn,(A1)+. The tail reads reset MMUSR,
       writes A2 to MMUSR, runs PTESTW and PTESTR, then reads MMUSR into D2. */
    const UWORD prog[] = {
        0xF500, 0x22C1, 0xF508, 0x22C2, 0xF510, 0x22C3, 0xF518, 0x22C4,
        0xF548, 0x22C5, 0xF568, 0x22C6, 0xF509, 0x22C7, 0xF56A, 0x22C1,
        0x4E7A, 0x0805, 0x4E7B, 0xA805, 0xF548, 0xF568, 0x4E7A, 0x2805, 0x4E71, 0x4E71
    };
    constexpr unsigned movec_word = sizeof(prog) / sizeof(prog[0]) - 10;
    ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(prog), 0);
    ULONG markers = M68KEmu_HeapAlloc(ctx, movec_word * 2, MEMF_CLEAR);
    CHK(code && markers, "HeapAlloc failed");
    for (unsigned i = 0; i < sizeof(prog) / sizeof(prog[0]); ++i)
        m68k_write16(ctx, code + i * 2, prog[i]);

    ctx->low_guard = FALSE;
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    m68k_write32(ctx, 4 * 4, M68KEMU_RTE_ADDR);
    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setSR(0x2000);
    for (int r = 0; r < 8; ++r)
    {
        cpu.setD(r, 0x12345670u + r);
        cpu.setA(r, markers + r * 2);
    }
    cpu.setA(1, markers);
    cpu.setA(7, ctx->stack_top - 16);
    cpu.engSetPC(code);

    for (unsigned i = 0; i < movec_word; i += 2)
    {
        std::array<u32, 8> d, a;
        for (int r = 0; r < 8; ++r)
        {
            d[r] = cpu.getD(r);
            a[r] = cpu.getA(r);
        }
        cpu.setCCR(0x1B);
        CHK(cpu.engFallback(), "MMU instruction did not retire");
        CHK(cpu.getPC() == code + 2 * (i + 1) && cpu.getPC0() == cpu.getPC(), "MMU PC");
        CHK(cpu.getCCR() == 0x1B, "MMU instruction changed CCR");
        for (int r = 0; r < 8; ++r)
            CHK(cpu.getD(r) == d[r] && cpu.getA(r) == a[r], "MMU instruction changed registers");

        CHK(cpu.engFallback() && cpu.getPC0() == code + 2 * (i + 2), "marker PC");
        CHK(m68k_read32(ctx, markers + i * 2) == d[prog[i + 1] & 7], "missing marker");
    }

    CHK(cpu.getD(0) != 0, "D0 must start nonzero for MOVEC");
    CHK(cpu.engFallback() && cpu.getPC0() == code + 2 * (movec_word + 2) &&
        cpu.getD(0) == 0 && !ctx->faulted, "MOVEC did not read reset MMUSR in one step");
    cpu.setA(2, 0x89ABCDEF);
    CHK(cpu.engFallback() && cpu.engFallback() && cpu.engFallback() && cpu.engFallback() &&
        cpu.getPC0() == code + 2 * (movec_word + 8) && cpu.getD(2) == 0x89ABCDE7,
        "PTEST did not preserve the MMUSR written by MOVEC");
    M68KEmu_DestroyContext(ctx);
    OK();
}

static void t_mmu_user_privilege()
{
    TEST("User-mode PFLUSHA and PTEST take vector 8");
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");

    const UWORD words[] = {
        0x46FC, 0x0000, 0xF518, 0x4E71, 0x4E71, /* MOVE #0,SR; PFLUSHA; NOP; NOP */
        0x3017, 0x222F, 0x0002, 0x4E71, 0x4E71  /* MOVE.W (SP),D0; MOVE.L 2(SP),D1 */
    };
    const ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(words), 0);
    CHK(code, "HeapAlloc failed");
    const ULONG mmu_pc = code + 4;
    const ULONG handler = code + 10;
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(ctx, code + i * 2, words[i]);
    ctx->low_guard = FALSE;
    m68k_write32(ctx, 8 * 4, handler);

    for (const UWORD op : {0xF518, 0xF548})
    {
        m68k_write16(ctx, mmu_pc, op);
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setA(7, ctx->stack_top - 16);
        cpu.setUSP(ctx->stack_top - 256);
        cpu.setD(0, 0x2000);
        cpu.engSetPC(code);

        CHK(cpu.engFallback() && cpu.getPC0() == mmu_pc, "MOVE to SR did not reach MMU word");
        CHK(cpu.engFallback() && cpu.getPC0() == handler, "vector 8 handler was not reached");
        CHK(cpu.engFallback() && cpu.engFallback() && cpu.getPC0() == handler + 6 &&
            !ctx->faulted, "vector 8 handler did not finish");
        CHK(cpu.getD(1) == mmu_pc, "stacked PC did not point to the MMU word");
        CHK(!(cpu.getD(0) & 0x2000), "stacked SR had S set");
    }

    M68KEmu_DestroyContext(ctx);
    OK();
}

static constexpr struct
{
    u16 selector;
    u32 written, expected;
} mmu_movec_cases[] = {
    {0x003, 0xFFFFFFFF, 0x00004000}, /* TC */
    {0x004, 0x12A5FFFF, 0x12A56364}, /* ITT0 */
    {0x005, 0x3496DFFF, 0x34964364}, /* ITT1 */
    {0x006, 0x56C3BFFF, 0x56C32364}, /* DTT0 */
    {0x007, 0x78E19FFF, 0x78E10364}, /* DTT1 */
    {0x805, 0x89ABCDEF, 0x89ABCDE7}, /* MMUSR */
    {0x806, 0x123457FF, 0x12345600}, /* URP */
    {0x807, 0xFEDCBFFF, 0xFEDCBE00}  /* SRP */
};

static void stage_movec(AROSMoira &cpu, u32 pc, u16 op, u16 extension)
{
    m68k_write16(cpu.ctx, pc, op);
    m68k_write16(cpu.ctx, pc + 2, extension);
    cpu.engSetPC(pc);
}

static bool step_movec(AROSMoira &cpu, u32 pc, u16 op, u16 extension)
{
    stage_movec(cpu, pc, op, extension);
    const u32 usp = cpu.getUSP();
    const u8 ccr = cpu.getCCR();
    return cpu.engFallback() && cpu.getPC() == pc + 4 && cpu.getPC0() == pc + 4 &&
        cpu.getUSP() == usp && cpu.getCCR() == ccr &&
        cpu.getIRD() == m68k_read16(cpu.ctx, pc + 4) &&
        cpu.getIRC() == m68k_read16(cpu.ctx, pc + 6);
}

static bool mmu_bank_round_trip(AROSMoira &cpu, u32 code, bool from_address)
{
    /* Bit 14 is writable in all of these registers. Change it in the second pass. */
    const u32 flip = (from_address) ? 0x4000 : 0;
    for (const auto &reg : mmu_movec_cases)
    {
        const u32 value = reg.written ^ flip;
        if (from_address)
            cpu.setA(2, value);
        else
            cpu.setD(1, value);
        const u16 src = (from_address) ? 0xA000 : 0x1000;
        if (!step_movec(cpu, code, 0x4E7B, src | reg.selector))
            return false;
        if (((from_address) ? cpu.getA(2) : cpu.getD(1)) != value)
            return false;
    }
    for (const auto &reg : mmu_movec_cases)
    {
        const u16 dst = (from_address) ? 0x1000 : 0xA000;
        cpu.setD(1, 0xFFFFFFFF);
        cpu.setA(2, 0xFFFFFFFF);
        if (!step_movec(cpu, code, 0x4E7A, dst | reg.selector))
            return false;
        if (((from_address) ? cpu.getD(1) : cpu.getA(2)) != (reg.expected ^ flip))
            return false;
    }
    return true;
}

static bool mmu_bank_reset_values(AROSMoira &cpu, u32 code)
{
    for (const auto &reg : mmu_movec_cases)
    {
        cpu.setD(1, 0xFFFFFFFF);
        if (!step_movec(cpu, code, 0x4E7A, 0x1000 | reg.selector) || cpu.getD(1))
            return false;
    }
    return true;
}

static void t_mmu_movec_bank()
{
    TEST("MOVEC MMU masks, register banks and vector 4");
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");
    const u32 code = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
    CHK(code, "HeapAlloc failed");
    const u32 handler = code + 8;
    ctx->low_guard = FALSE;
    m68k_write32(ctx, 4 * 4, handler);
    m68k_write16(ctx, code + 4, 0x7C2A); /* MOVEQ #42,D6 */
    m68k_write16(ctx, handler, 0x7E63);  /* MOVEQ #99,D7 */

    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setA(7, ctx->stack_top - 16);
    cpu.setUSP(ctx->stack_top - 256);
    cpu.setCCR(0x1B);
    CHK(mmu_bank_round_trip(cpu, code, false), "Dn write or An read of the MMU bank");
    CHK(mmu_bank_round_trip(cpu, code, true), "An write or Dn read of the MMU bank");
    CHK(cpu.engFallback() && cpu.getPC0() == code + 6 && cpu.getD(6) == 42,
        "instruction after MOVEC did not run");
    CHK(ctx->last_exc == 0 && cpu.getD(7) == 0, "MMU MOVEC entered vector 4");

    AROSMoira other(ctx);
    other.setModel(Model::M68LC040);
    other.reset();
    other.setA(7, ctx->stack_top - 512);
    CHK(mmu_bank_reset_values(other, code), "MMU registers leaked to another CPU");
    CHK(step_movec(cpu, code, 0x4E7A, 0x1807) && cpu.getD(1) == 0xFEDCFE00,
        "original CPU lost its SRP");
    cpu.reset();
    cpu.setA(7, ctx->stack_top - 16);
    CHK(mmu_bank_reset_values(cpu, code), "CPU reset did not clear the MMU bank");

    stage_movec(cpu, code, 0x4E7A, 0x1808);
    CHK(cpu.engFallback() && cpu.getPC0() == handler && ctx->last_exc == 4 &&
        cpu.engFallback() && cpu.getD(7) == 99 && m68k_read32(ctx, 4 * 4) == handler,
        "unsupported MOVEC did not run the program vector 4 handler");
    M68KEmu_DestroyContext(ctx);
    OK();
}

static void t_mmu_movec_user()
{
    TEST("User MOVEC takes vector 8 and preserves the MMU bank and registers");
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");
    const u32 code = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
    CHK(code, "HeapAlloc failed");
    const u32 handler = code + 8, sp = ctx->stack_top - 16, usp = sp - 256;
    ctx->low_guard = FALSE;
    m68k_write32(ctx, 8 * 4, handler);
    m68k_write16(ctx, handler, 0x4E7A);     /* MOVEC MMUSR,D3 */
    m68k_write16(ctx, handler + 2, 0x3805);

    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setA(7, sp);
    cpu.setUSP(usp);
    cpu.setD(0, 0x12345001);
    stage_movec(cpu, code, 0x4E7B, 0x0805);
    cpu.engFallback();
    for (const u16 op : {0x4E7A, 0x4E7B})
    {
        cpu.setA(7, sp);
        cpu.setD(2, 0x87654001);
        cpu.setD(3, 0);
        cpu.setSR(0x001B);
        stage_movec(cpu, code, op, 0x2805);
        CHK(cpu.engFallback() && cpu.getPC0() == handler && ctx->last_exc == 8,
            "user MOVEC did not take vector 8");
        CHK(cpu.getA(7) == sp - 8 && m68k_read16(ctx, sp - 8) == 0x001B &&
            m68k_read32(ctx, sp - 6) == code && m68k_read16(ctx, sp - 2) == 8 * 4,
            "user MOVEC stacked the wrong SR, PC or vector word");
        CHK(cpu.getD(2) == 0x87654001 && cpu.getUSP() == usp && cpu.engFallback() &&
            cpu.getPC0() == handler + 4 && cpu.getD(3) == 0x12345001,
            "user MOVEC changed the operand, USP or MMUSR");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

static void t_mmu_movec_preempted(bool trace)
{
    TEST((trace) ? "Pending trace preempts MOVEC" : "Pending interrupt preempts MOVEC");
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");
    const u32 code = M68KEmu_HeapAlloc(ctx, 24, MEMF_CLEAR);
    CHK(code, "HeapAlloc failed");
    const u32 handler = code + 6, sp = ctx->stack_top - 16, usp = sp - 256;
    const unsigned vector = (trace) ? 9 : 27;
    ctx->low_guard = FALSE;
    m68k_write32(ctx, vector * 4, handler);
    m68k_write16(ctx, code, 0x4E71);     /* NOP to schedule a trace or sample IPL. */
    m68k_write16(ctx, handler, 0x4E6A); /* MOVE USP,A2 at the MOVEC fall-through PC. */
    m68k_write16(ctx, handler + 2, 0x4E7A);
    m68k_write16(ctx, handler + 4, 0x3805); /* MOVEC MMUSR,D3 */

    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setA(7, sp);
    cpu.setUSP(usp);
    cpu.setD(0, 0x12345001);
    stage_movec(cpu, code + 14, 0x4E7B, 0x0805);
    cpu.engFallback();
    for (const u16 op : {0x4E7A, 0x4E7B})
    {
        cpu.setA(2, 0);
        cpu.setA(7, sp);
        cpu.setD(1, 0x87654001);
        cpu.setD(3, 0);
        cpu.setSR((trace) ? 0xA000 : 0x2000);
        cpu.setIPL((trace) ? 0 : 3);
        stage_movec(cpu, code + 2, op, 0x1805);
        cpu.engSetPC(code);
        CHK(cpu.engFallback() && cpu.getPC0() == code + 2, "NOP did not reach MOVEC");
        CHK(cpu.engFallback() && cpu.getPC0() == handler && ctx->last_exc == vector &&
            m68k_read32(ctx, sp - 6) == code + 2, "event did not preempt MOVEC");
        cpu.setIPL(0);
        CHK(cpu.getD(1) == 0x87654001 && cpu.engFallback() && cpu.getA(2) == usp &&
            cpu.engFallback() && cpu.getPC0() == handler + 6 && cpu.getD(3) == 0x12345001,
            "preempted MOVEC changed the operand, USP or MMUSR");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

static unsigned input_console_calls;

static IPTR input_console_thunk(M68KEmuContext *, void *)
{
    ++input_console_calls;
    return 1;
}

static void check_input_console_calls(M68KEmuContext *ctx, ULONG code, ULONG stack_samples,
                                      ULONG console)
{
    ULONG regs[15] = {};
    regs[9] = stack_samples;
    regs[14] = console;
    ULONG result = 0;
    input_console_calls = 0;
    bool complete = M68KEmu_CallInputCallback(ctx, code, regs, &result);
    ULONG sp = m68k_read32(ctx, stack_samples);
    bool returned = complete && result == 1 && input_console_calls == 1 &&
                    sp && m68k_read32(ctx, stack_samples + 4) == sp;

    regs[2] = 1;
    m68k_write32(ctx, stack_samples + 4, 0);
    input_console_calls = 0;
    bool stopped = !M68KEmu_CallInputCallback(ctx, code, regs, &result);
    const char *reason = static_cast<AROSMoira *>(ctx->input_cpu)->input_failure;
    bool refused = stopped && reason && std::strcmp(reason, "unsupported library call") == 0 &&
                   input_console_calls == 1 && sp && m68k_read32(ctx, stack_samples + 4) == sp;
    CHK(returned, "RawKeyConvert did not return D0 to the next instruction with A7 restored");
    CHK(refused, "BeginIO after RawKeyConvert did not end the callback as unsupported");
    OK();
}

static void t_input_console_callback()
{
    TEST("Input callback: RawKeyConvert return and BeginIO refusal");
    M68KEmuLibBase base = {};
    M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    static const M68KThunkEntry manual_console[] = {
        {30, input_console_thunk}, {48, input_console_thunk}
    };
    const UWORD words[] = {
        0x22CF,         /* MOVE.L A7,(A1)+ */
        0x4EAE, 0xFFD0, /* JSR -48(A6) */
        0x22CF,         /* MOVE.L A7,(A1)+ */
        0x4A82,         /* TST.L D2 */
        0x6704,         /* BEQ.S to RTS */
        0x4EAE, 0xFFE2, /* JSR -30(A6) */
        0x4E75          /* RTS */
    };
    ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(words), 0);
    ULONG stack_samples = M68KEmu_HeapAlloc(ctx, 2 * sizeof(ULONG), MEMF_CLEAR);
    ULONG console = M68KEmu_SetupLibBase(ctx, 1, "console.device", 8,
                                       manual_console, 2, nullptr, 0);
    if (!code || !stack_samples || !console || !M68KEmu_PrepareInputCallback(ctx))
    {
        M68KEmu_DestroyContext(ctx);
        NG("console callback setup failed");
    }

    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(ctx, code + i * 2, words[i]);
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    check_input_console_calls(ctx, code, stack_samples, console);
    M68KEmu_FreeInputCallback(ctx);
    M68KEmu_DestroyContext(ctx);
}

static ULONG input_message_port, input_posted;
static constexpr ULONG INPUT_MESSAGE_BYTES = 24;
static constexpr ULONG INPUT_MESSAGE_DATA = 0x1234ABCD;

extern "C" BOOL m68k_input_putmsg(M68KEmuContext *ctx, ULONG port, ULONG msg)
{
    if (port != input_message_port || !m68k_in_mem(ctx, msg, INPUT_MESSAGE_BYTES) ||
        m68k_read16(ctx, msg + M68K_SIZEOF_MESSAGE - 2) != INPUT_MESSAGE_BYTES ||
        m68k_read32(ctx, msg + M68K_SIZEOF_MESSAGE) != INPUT_MESSAGE_DATA)
        return FALSE;
    input_posted = msg;
    return TRUE;
}

static IPTR input_alloc_thunk(M68KEmuContext *ctx, void *cpu)
{
    return M68KEmu_HeapAlloc(ctx, THUNK_D(0), THUNK_D(1));
}

static IPTR input_free_thunk(M68KEmuContext *ctx, void *cpu)
{
    M68KEmu_HeapFree(ctx, THUNK_A(1), THUNK_D(0));
    return 0;
}

static void check_input_message_callback(M68KEmuContext *ctx, ULONG code)
{
    ULONG regs[15] = {};
    ULONG result = 0;
    regs[8] = input_message_port;
    regs[14] = ctx->m68k_sysbase;

    input_posted = 0;
    bool posted = M68KEmu_CallInputCallback(ctx, code, regs, &result) && !result && input_posted;
    ULONG msg = input_posted;
    if (msg)
        M68KEmu_HeapFree(ctx, msg, INPUT_MESSAGE_BYTES);
    ULONG available = M68KEmu_HeapAvail(ctx, 0);

    regs[2] = 1;
    bool freed = M68KEmu_CallInputCallback(ctx, code, regs, &result) && !result &&
                 M68KEmu_HeapAvail(ctx, 0) == available;
    regs[2] = 0;
    regs[8] = 0;
    input_posted = 0;
    bool stopped = !M68KEmu_CallInputCallback(ctx, code, regs, &result);
    const char *reason = static_cast<AROSMoira *>(ctx->input_cpu)->input_failure;
    bool refused = stopped && !input_posted && reason &&
                   std::strcmp(reason, "PutMsg could not be delivered") == 0;

    regs[8] = input_message_port;
    bool outstanding = M68KEmu_CallInputCallback(ctx, code, regs, &result) && input_posted &&
                       M68KEmu_HeapAvail(ctx, 0) < available;
    input_arena = ctx->mem;
    input_arena_size = ctx->mem_size;
    M68KEmu_FreeInputCallback(ctx);
    M68KEmu_DestroyContext(ctx);
    CHK(posted, "the 68k handler did not allocate and post its message");
    CHK(freed, "the 68k handler did not return its allocation to the heap");
    CHK(refused, "PutMsg to the wrong port did not end the 68k handler");
    CHK(outstanding && !input_arena, "context destruction did not release the live allocation");
    OK();
}

static void t_input_message_callback()
{
    TEST("Input callback: allocate, post, free and exit");
    M68KEmuLibBase base = {};
    M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    static const M68KThunkEntry manual_exec[] = {
        {198, input_alloc_thunk}, {210, input_free_thunk}
    };
    constexpr ULONG flags = MEMF_PUBLIC | MEMF_CLEAR;
    const UWORD words[] = {
        0x7018,                                       /* MOVEQ #24,D0 */
        0x223C, flags >> 16, flags & 0xFFFF,          /* MOVE.L #flags,D1 */
        0x4EAE, 0xFF3A,                               /* JSR -198(A6) */
        0x2240,                                       /* MOVEA.L D0,A1 */
        0x237C, INPUT_MESSAGE_DATA >> 16, INPUT_MESSAGE_DATA & 0xFFFF,
        M68K_SIZEOF_MESSAGE,                           /* MOVE.L #payload,20(A1) */
        0x337C, INPUT_MESSAGE_BYTES, M68K_SIZEOF_MESSAGE - 2, /* MOVE.W #24,18(A1) */
        0x4A82, 0x6606,                               /* TST.L D2; BNE.S to free */
        0x4EAE, 0xFE92, 0x4E75,                       /* JSR -366(A6); RTS */
        0x7018, 0x4EAE, 0xFF2E, 0x4E75                /* MOVEQ #24,D0; JSR -210(A6); RTS */
    };
    ULONG code = M68KEmu_HeapAlloc(ctx, sizeof(words), 0);
    input_message_port = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_MSGPORT, MEMF_CLEAR);
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 366 / 6, manual_exec,
                                           sizeof(manual_exec) / sizeof(manual_exec[0]),
                                           nullptr, 0);
    if (!code || !input_message_port || !ctx->m68k_sysbase || !M68KEmu_PrepareInputCallback(ctx))
    {
        M68KEmu_DestroyContext(ctx);
        NG("callback setup failed");
    }

    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(ctx, code + i * 2, words[i]);
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    check_input_message_callback(ctx, code);
}

static void t_fline_after_040()
{
    TEST("Unconsumed F-line after emulated 68040 instruction faults instead of looping");
    M68KEmuLibBase base = {};
    M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");

    ULONG code = M68KEmu_HeapAlloc(ctx, 0x100, MEMF_CLEAR);
    ULONG handler = M68KEmu_HeapAlloc(ctx, 0x40, MEMF_CLEAR);
    CHK(code && handler, "HeapAlloc failed");

    ctx->low_guard = FALSE;
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    m68k_write16(ctx, M68KEMU_FAULT_STUB, 0xA0FF);
    m68k_write32(ctx, M68K_VEC_LINEA, M68KEMU_RTE_ADDR);
    for (unsigned v = 2; v < 48; v++)
        if (v != 10)
            m68k_write32(ctx, v * 4, M68KEMU_FAULT_STUB);

    /* 1. CINVA NC (0xF418, emulated by emulate040, sets vector 11 to RTE_ADDR),
          then an unconsumed F-line (0xFA00), once right after it and once after
          a NOP. Without restoring vector 11 to FAULT_STUB, 0xFA00 loops forever.
          The fault must name the F-line word, in the report and in the frame. */
    for (unsigned gap = 0; gap < 2; ++gap)
    {
        const UWORD prog_gap[] = { 0xF418, 0x4E71, 0xFA00, 0x4E75 };
        const UWORD prog_adjacent[] = { 0xF418, 0xFA00, 0x4E75, 0x4E71 };
        const UWORD *prog = gap ? prog_gap : prog_adjacent;
        ULONG fline_at = code + (gap ? 4 : 2);
        ULONG exit_at = code + 0x40;
        for (size_t i = 0; i < 4; ++i)
            m68k_write16(ctx, code + static_cast<ULONG>(i) * 2, prog[i]);
        m68k_write16(ctx, exit_at, 0x4E71);

        ctx->low_guard = FALSE;
        m68k_write32(ctx, 11 * 4, M68KEMU_FAULT_STUB);
        ctx->faulted = FALSE;
        ctx->last_exc = 0;
        ctx->last_exc_pc = 0;
        ctx->running = TRUE;
        ctx->low_guard = TRUE;
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setSR(0x2000);
        ULONG sp = ctx->stack_top - 16;
        m68k_write32(ctx, sp, exit_at);
        cpu.setA(7, sp);
        cpu.engSetPC(code);

        unsigned steps = 0;
        ULONG frame_pc = 0;
        UWORD frame_word = 0;
        while (ctx->running && !ctx->faulted && steps < 400)
        {
            if (cpu.getPC0() == exit_at)
                break;
            if (cpu.getPC0() == M68KEMU_FAULT_STUB)
            {
                frame_pc = m68k_read32(ctx, cpu.getA(7) + 2);
                frame_word = m68k_read16(ctx, cpu.getA(7) + 6);
            }
            cpu.execute();
            steps++;
        }
        CHK(steps < 400 && ctx->faulted == TRUE && ctx->last_exc == 11 &&
            m68k_read32(ctx, 11 * 4) == M68KEMU_FAULT_STUB,
            gap ? "unconsumed F-line after CINVA and a NOP looped or missed fault stub"
                : "unconsumed F-line right after CINVA looped or missed fault stub");
        CHK(ctx->last_exc_pc == fline_at && frame_pc == fline_at && frame_word == 0x002C,
            "F-line fault did not report the F-line word or its frame");
    }

    /* 2. An F-line handler the program put in vector 11 must not be clobbered. */
    {
        /* handler: MOVEQ #42,D0; ADDQ.L #2,2(SP); RTE */
        const UWORD hwords[] = { 0x702A, 0x54AF, 0x0002, 0x4E73 };
        for (size_t i = 0; i < 4; ++i)
            m68k_write16(ctx, handler + static_cast<ULONG>(i) * 2, hwords[i]);
        /* prog: unconsumed F-line (0xFA00); RTS */
        const UWORD prog[] = { 0xFA00, 0x4E75 };
        ULONG exit_at = code + 0x40;
        for (size_t i = 0; i < 2; ++i)
            m68k_write16(ctx, code + static_cast<ULONG>(i) * 2, prog[i]);
        m68k_write16(ctx, exit_at, 0x4E71);

        ctx->low_guard = FALSE;
        m68k_write32(ctx, 11 * 4, handler);
        ctx->faulted = FALSE;
        ctx->last_exc = 0;
        ctx->running = TRUE;
        ctx->low_guard = TRUE;
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setSR(0x2000);
        ULONG sp = ctx->stack_top - 16;
        m68k_write32(ctx, sp, exit_at);
        cpu.setA(7, sp);
        cpu.engSetPC(code);

        unsigned steps = 0;
        while (ctx->running && !ctx->faulted && steps < 400)
        {
            if (cpu.getPC0() == exit_at)
                break;
            cpu.execute();
            steps++;
        }
        CHK(!ctx->faulted && cpu.getPC0() == exit_at && cpu.getD(0) == 42 && m68k_read32(ctx, 11 * 4) == handler,
            "program vector 11 handler was clobbered or did not run");
    }

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_odd_vbr_vectors()
{
    TEST("Odd VBR: willExecute masks bit 0 for all vector slots");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");

    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    ULONG code = M68KEmu_HeapAlloc(ctx, 64, 0);
    CHK(vbr && code, "alloc failed");
    memset(ctx->mem + vbr, 0, 256);
    ULONG exit_at = code + 48;
    m68k_write16(ctx, exit_at, 0x4E71);               /* NOP sentinel */
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);      /* RTE */
    m68k_write16(ctx, M68KEMU_FAULT_STUB, 0x4E75);    /* RTS */

    /* Helper: run one short 68k sequence in supervisor mode with VBR = vbr | 1. */
    auto run_with_odd_vbr = [&](const UWORD *prog, size_t nwords, bool &faulted, ULONG &last_exc) -> ULONG {
        for (size_t i = 0; i < nwords; ++i)
            m68k_write16(ctx, code + static_cast<ULONG>(i) * 2, prog[i]);
        ctx->faulted = FALSE;
        ctx->last_exc = 0;
        ctx->running = TRUE;
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68020);
        cpu.reset();
        cpu.setVBR(vbr | 1U);
        cpu.setSR(0x2000);
        ULONG sp = ctx->stack_top - 16;
        m68k_write32(ctx, sp, exit_at);
        cpu.setA(7, sp);
        cpu.engSetPC(code);
        for (int step = 0; step < 64 && !ctx->faulted; ++step)
        {
            ULONG pc = cpu.getPC0();
            if (pc == exit_at)
                break;
            if (pc == M68KEMU_FAULT_STUB)
            {
                ctx->faulted = TRUE;
                break;
            }
            cpu.execute();
        }
        faulted = ctx->faulted != FALSE;
        last_exc = ctx->last_exc;
        return cpu.getD(0);
    };

    /* 1. Unimplemented 68040 MOVEC TC,D0 (vector 4): writes RTE to masked slot 4,
          leaves adjacent slot 5 sentinel untouched, sets D0 = 0 and continues. */
    m68k_write32(ctx, vbr + 4 * 4, 0);
    m68k_write32(ctx, vbr + 5 * 4, 0xAABBCCDDu);
    const UWORD movec_prog[] = { 0x70FF, 0x4E7A, 0x0003, 0x5E80, 0x4E75 }; /* MOVEQ #-1,D0; MOVEC TC,D0; ADDQ.L #7,D0; RTS */
    bool faulted = false;
    ULONG last_exc = 0;
    ULONG d0 = run_with_odd_vbr(movec_prog, 5, faulted, last_exc);
    CHK(!faulted && d0 == 7 &&
        m68k_read32(ctx, vbr + 4 * 4) == M68KEMU_RTE_ADDR &&
        m68k_read32(ctx, vbr + 5 * 4) == 0xAABBCCDDu,
        "odd VBR MOVEC wrote wrong slot or corrupted adjacent slot");

    /* 2. 68040 CPUSHA BC F-line (vector 11): writes RTE to masked slot 11,
          leaves slot 12 sentinel untouched, continues cleanly. */
    m68k_write32(ctx, vbr + 11 * 4, 0);
    m68k_write32(ctx, vbr + 12 * 4, 0xAABBCCDDu);
    const UWORD cpush_prog[] = { 0x7009, 0xF4F8, 0x5280, 0x4E75 }; /* MOVEQ #9,D0; CPUSHA BC; ADDQ.L #1,D0; RTS */
    d0 = run_with_odd_vbr(cpush_prog, 4, faulted, last_exc);
    CHK(!faulted && d0 == 10 &&
        m68k_read32(ctx, vbr + 11 * 4) == M68KEMU_RTE_ADDR &&
        m68k_read32(ctx, vbr + 12 * 4) == 0xAABBCCDDu,
        "odd VBR CPUSHA wrote wrong slot or corrupted adjacent slot");

    /* 3. Unhandled ILLEGAL (vector 4): with slot 4 == 0 and non-zero adjacent slot 5,
          willExecute must see vec == 0 at masked slot 4 and write M68KEMU_FAULT_STUB there. */
    m68k_write32(ctx, vbr + 4 * 4, 0);
    m68k_write32(ctx, vbr + 5 * 4, 0xAABBCCDDu);
    const UWORD ill_prog[] = { 0x4AFC, 0x4E75 }; /* ILLEGAL; RTS */
    run_with_odd_vbr(ill_prog, 2, faulted, last_exc);
    CHK(faulted && last_exc == 4 &&
        m68k_read32(ctx, vbr + 4 * 4) == M68KEMU_FAULT_STUB &&
        m68k_read32(ctx, vbr + 5 * 4) == 0xAABBCCDDu,
        "odd VBR ILLEGAL missed zero masked slot or corrupted slot 5");

    /* 4. Unhandled TRAP #0 (vector 32): with slot 32 == 0 and non-zero adjacent slot 33,
          willExecute's generic vec == 0 branch must write M68KEMU_FAULT_STUB to masked slot 32. */
    m68k_write32(ctx, vbr + 32 * 4, 0);
    m68k_write32(ctx, vbr + 33 * 4, 0xAABBCCDDu);
    const UWORD trap_prog[] = { 0x4E40, 0x4E75 }; /* TRAP #0; RTS */
    run_with_odd_vbr(trap_prog, 2, faulted, last_exc);
    CHK(faulted && last_exc == 32 &&
        m68k_read32(ctx, vbr + 32 * 4) == M68KEMU_FAULT_STUB &&
        m68k_read32(ctx, vbr + 33 * 4) == 0xAABBCCDDu,
        "odd VBR TRAP #0 missed zero masked slot or corrupted slot 33");

    /* 5. Model::M68000 ignores VBR even if reg.vbr is nonzero (e.g. setModel without reset):
          willExecute must address vector 32 at base 0 and leave vbr + 32*4 untouched. */
    m68k_write32(ctx, 32 * 4, 0);
    m68k_write32(ctx, vbr + 32 * 4, 0x11223344u);
    {
        for (size_t i = 0; i < 2; ++i)
            m68k_write16(ctx, code + static_cast<ULONG>(i) * 2, trap_prog[i]);
        ctx->faulted = FALSE;
        ctx->last_exc = 0;
        ctx->running = TRUE;
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68000);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setSR(0x2000);
        ULONG sp = ctx->stack_top - 16;
        m68k_write32(ctx, sp, exit_at);
        cpu.setA(7, sp);
        cpu.engSetPC(code);
        for (int step = 0; step < 32 && !ctx->faulted; ++step)
        {
            ULONG pc = cpu.getPC0();
            if (pc == exit_at)
                break;
            if (pc == M68KEMU_FAULT_STUB)
            {
                ctx->faulted = TRUE;
                break;
            }
            cpu.execute();
        }
        CHK(ctx->faulted && ctx->last_exc == 32 &&
            m68k_read32(ctx, 32 * 4) == M68KEMU_FAULT_STUB &&
            m68k_read32(ctx, vbr + 32 * 4) == 0x11223344u,
            "68000 TRAP #0 used reg.vbr instead of base 0");
    }

    M68KEmu_DestroyContext(ctx);
    OK();
}

static IPTR vbr_supervisor_thunk(M68KEmuContext *ctx, void *cpu)
{
    m68k_ts(ctx)->sv_redirect = M68KEmu_GetA(cpu, 5);
    return 0;
}

static IPTR vbr_const_thunk(M68KEmuContext *, void *)
{
    return 0x1234;
}

static void run_linea(M68KEmuContext *ctx, ULONG table, ULONG word, ULONG handler)
{
    const ULONG slot = table + M68K_VEC_LINEA;
    const ULONG target = (handler) ? handler : M68KEMU_FAULT_STUB;
    const ULONG saved = (handler) ? handler : m68k_read32(ctx, slot);
    ULONG regs[15] = {};
    regs[1] = (table) ? table | 1u : 0;
    regs[8] = slot;
    regs[9] = handler;
    regs[14] = ctx->m68k_sysbase;
    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.startNested(ctx->entry_point, ctx->stack_top, regs);
    ctx->running = TRUE;

    bool frame = false;
    unsigned visits = 0;
    for (unsigned step = 0; step < 24 && ctx->running && !cpu.nested_done; ++step)
    {
        if (cpu.getPC0() == word)
        {
            ++visits;
            CHK(visits == 1, "retried the unclaimed Line-A word");
        }
        if (cpu.getPC0() == target)
        {
            const ULONG sp = cpu.getA(7);
            frame = m68k_read32(ctx, sp + 2) == word &&
                    m68k_read16(ctx, sp + 6) == M68K_VEC_LINEA;
        }
        cpu.runGuestInstructions(false);
    }
    CHK(frame && visits == 1, "missing or incorrect Line-A frame");
    CHK((cpu.getVBR() & ~1u) == table && m68k_read32(ctx, slot) == saved, "wrong vector");
    if (handler)
    {
        CHK(cpu.nested_returned && !ctx->faulted && cpu.getD(2) == 1, "handler or return");
        CHK(cpu.getD(3) == 0x1234 && cpu.getD(0) == 0x1234, "library call before or after");
    }
    else
    {
        CHK(!ctx->running && ctx->faulted && ctx->last_exc == 10 && ctx->last_exc_pc == word,
            "missing Line-A fault at the opcode");
    }
    OK();
}

static void t_linea(const char *name, bool moved, bool install)
{
    TEST(name);
    M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "CreateContext failed");
    const M68KThunkEntry thunks[] = {{60, vbr_const_thunk}};
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 64, thunks, 1, nullptr, 0);
    const ULONG code = M68KEmu_HeapAlloc(ctx, 64, MEMF_CLEAR);
    const ULONG table = (moved) ? M68KEmu_HeapAlloc(ctx, M68KEMU_VECTORS_SIZE, MEMF_CLEAR) : 0;
    if (!ctx->m68k_sysbase || !code || (moved && !table))
    {
        M68KEmu_DestroyContext(ctx);
        NG("Line-A setup failed");
    }

    /* Let startup install the real vectors and stubs. Only run RTS here. */
    ctx->entry_point = code;
    m68k_write16(ctx, code, 0x4E75);
    M68KEmu_Execute(ctx);

    ULONG p = code;
    auto emit = [&](UWORD op) {
        m68k_write16(ctx, p, op);
        p += 2;
    };
    emit(0x4E7B); emit(0x1801);                 /* MOVEC D1,VBR */
    if (install)
        emit(0x2089);                           /* MOVE.L A1,(A0) */
    emit(0x4EAE); emit(0xFFC4);                 /* JSR -60(A6) */
    emit(0x2600); emit(0x7000);                 /* MOVE.L D0,D3 then clear D0 */
    const ULONG word = p;
    emit(M68K_OP_ALINE);                        /* same word outside the table */
    emit(0x4EAE); emit(0xFFC4);                 /* JSR -60(A6) */
    emit(0x4E75);                               /* RTS */
    const ULONG handler = p;
    emit(0x5282);                               /* ADDQ.L #1,D2 */
    emit(0x54AF); emit(2);                      /* ADDQ.L #2,2(SP) */
    emit(M68K_OP_RTE);
    run_linea(ctx, table, word, (install) ? handler : 0);
    M68KEmu_DestroyContext(ctx);
}

static void t_linea_vbr_supervisor()
{
    TEST("Line-A thunks and Supervisor() borrow and restore masked VBR slot");
    static const M68KThunkEntry exec_thunks[] = {
        {30, vbr_supervisor_thunk},
        {60, vbr_const_thunk}
    };
    auto setup = [&](M68KEmuLibBase &base, ULONG &vbr1, ULONG &vbr2, ULONG &seen_slot, ULONG &code) -> M68KEmuContext * {
        M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
        if (!ctx)
            return nullptr;
        ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 64, exec_thunks, 2, nullptr, 0);
        vbr1 = M68KEmu_HeapAlloc(ctx, 0x100, 0);
        vbr2 = M68KEmu_HeapAlloc(ctx, 0x100, 0);
        seen_slot = M68KEmu_HeapAlloc(ctx, 4, 0);
        code = M68KEmu_HeapAlloc(ctx, 0x200, 0);
        if (!ctx->m68k_sysbase || !vbr1 || !vbr2 || !seen_slot || !code)
        {
            M68KEmu_DestroyContext(ctx);
            return nullptr;
        }
        return ctx;
    };
    auto emit16 = [](M68KEmuContext *ctx, ULONG &p, UWORD w) { m68k_write16(ctx, p, w); p += 2; };
    auto emit32 = [&](M68KEmuContext *ctx, ULONG &p, ULONG v) { emit16(ctx, p, UWORD(v >> 16)); emit16(ctx, p, UWORD(v)); };

    /* 1. Even relocated VBR with copied M68KEMU_RTE_ADDR at vbr1 + 0x28:
          Supervisor() must still reach SV_TRAMP_ADDR and run user_even. */
    {
        M68KEmuLibBase base = {};
        ULONG vbr1 = 0, vbr2 = 0, seen_slot = 0, code = 0;
        M68KEmuContext *ctx = setup(base, vbr1, vbr2, seen_slot, code);
        CHK(ctx, "case 1 setup failed");
        ULONG user_even = code + 0x100;
        ULONG p = user_even;
        emit16(ctx, p, 0x203C); emit32(ctx, p, 0x1111);      /* MOVE.L #$1111,D0 */
        emit16(ctx, p, 0x4E73);                              /* RTE */
        p = code;
        emit16(ctx, p, 0x203C); emit32(ctx, p, vbr1);        /* MOVE.L #vbr1,D0 */
        emit16(ctx, p, 0x4E7B); emit16(ctx, p, 0x0801);      /* MOVEC D0,VBR */
        emit16(ctx, p, 0x2A7C); emit32(ctx, p, user_even);   /* MOVEA.L #user_even,A5 */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFE2);      /* JSR -30(A6) Supervisor */
        emit16(ctx, p, 0x4E75);                              /* RTS */
        m68k_write32(ctx, vbr1 + M68K_VEC_LINEA, M68KEMU_RTE_ADDR);
        ctx->entry_point = code;
        LONG r1 = M68KEmu_Execute(ctx);
        ULONG slot1 = m68k_read32(ctx, vbr1 + M68K_VEC_LINEA);
        ULONG low = m68k_read32(ctx, M68K_VEC_LINEA);
        M68KEmu_DestroyContext(ctx);
        CHK(r1 == 0x1111 && slot1 == M68KEMU_RTE_ADDR && low == M68KEMU_RTE_ADDR,
            "Supervisor() with relocated even VBR failed");
    }

    /* 2. Odd relocated VBR (vbr1 | 1) with custom sentinel at vbr1 + 0x28:
          plain LVO thunk, then Supervisor() whose handler checks vbr1 + 0x28
          is already restored, switches VBR to (vbr2 | 1), calls LVO -60,
          returns via RTE, and caller calls LVO -60 under (vbr2 | 1). */
    {
        M68KEmuLibBase base = {};
        ULONG vbr1 = 0, vbr2 = 0, seen_slot = 0, code = 0;
        M68KEmuContext *ctx = setup(base, vbr1, vbr2, seen_slot, code);
        CHK(ctx, "case 2 setup failed");
        ULONG user_odd = code + 0x100;
        ULONG p = user_odd;
        emit16(ctx, p, 0x2239); emit32(ctx, p, vbr1 + M68K_VEC_LINEA); /* MOVE.L (vbr1+0x28).L,D1 */
        emit16(ctx, p, 0x23C1); emit32(ctx, p, seen_slot);             /* MOVE.L D1,(seen_slot).L */
        emit16(ctx, p, 0x203C); emit32(ctx, p, vbr2 | 1);              /* MOVE.L #(vbr2|1),D0 */
        emit16(ctx, p, 0x4E7B); emit16(ctx, p, 0x0801);                /* MOVEC D0,VBR */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFC4);                /* JSR -60(A6) -> D0=$1234 */
        emit16(ctx, p, 0x0680); emit32(ctx, p, 0x1000);                /* ADDI.L #$1000,D0 -> $2234 */
        emit16(ctx, p, 0x4E73);                                        /* RTE */
        p = code;
        emit16(ctx, p, 0x203C); emit32(ctx, p, vbr1 | 1);              /* MOVE.L #(vbr1|1),D0 */
        emit16(ctx, p, 0x4E7B); emit16(ctx, p, 0x0801);                /* MOVEC D0,VBR */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFC4);                /* JSR -60(A6) -> D0=$1234 */
        emit16(ctx, p, 0x2400);                                        /* MOVE.L D0,D2 */
        emit16(ctx, p, 0x2A7C); emit32(ctx, p, user_odd);              /* MOVEA.L #user_odd,A5 */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFE2);                /* JSR -30(A6) -> D0=$2234 */
        emit16(ctx, p, 0xD480);                                        /* ADD.L D0,D2 -> $3468 */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFC4);                /* JSR -60(A6) under vbr2|1 */
        emit16(ctx, p, 0xD082);                                        /* ADD.L D2,D0 -> $469C */
        emit16(ctx, p, 0x4E75);                                        /* RTS */
        m68k_write32(ctx, vbr1 + M68K_VEC_LINEA, 0x55AA55AAu);
        m68k_write32(ctx, vbr1 + M68K_VEC_LINEA + 4, 0x66BB66BBu);
        m68k_write32(ctx, vbr2 + M68K_VEC_LINEA, 0x77CC77CCu);
        m68k_write32(ctx, seen_slot, 0);
        ctx->entry_point = code;
        LONG r2 = M68KEmu_Execute(ctx);
        ULONG seen_v = m68k_read32(ctx, seen_slot);
        ULONG slot1 = m68k_read32(ctx, vbr1 + M68K_VEC_LINEA);
        ULONG adj1 = m68k_read32(ctx, vbr1 + M68K_VEC_LINEA + 4);
        ULONG slot2 = m68k_read32(ctx, vbr2 + M68K_VEC_LINEA);
        ULONG low = m68k_read32(ctx, M68K_VEC_LINEA);
        M68KEmu_DestroyContext(ctx);
        CHK(r2 == 0x469C && seen_v == 0x55AA55AAu && slot1 == 0x55AA55AAu &&
            adj1 == 0x66BB66BBu && slot2 == 0x77CC77CCu && low == M68KEMU_RTE_ADDR,
            "odd VBR Line-A borrow/restore or VBR switch inside Supervisor() failed");
    }

    /* 3. Odd low-memory VBR (0x201 -> slot 0x228 < 0x400 under low_guard):
          borrowing and restoring must bypass low_guard cleanly. */
    {
        M68KEmuLibBase base = {};
        ULONG vbr1 = 0, vbr2 = 0, seen_slot = 0, code = 0;
        M68KEmuContext *ctx = setup(base, vbr1, vbr2, seen_slot, code);
        CHK(ctx, "case 3 setup failed");
        const ULONG low_vbr = 0x200;
        ULONG user_low = code + 0x100;
        ULONG p = user_low;
        emit16(ctx, p, 0x203C); emit32(ctx, p, 0x1111);                /* MOVE.L #$1111,D0 */
        emit16(ctx, p, 0x4E73);                                        /* RTE */
        p = code;
        emit16(ctx, p, 0x203C); emit32(ctx, p, low_vbr | 1);           /* MOVE.L #$201,D0 */
        emit16(ctx, p, 0x4E7B); emit16(ctx, p, 0x0801);                /* MOVEC D0,VBR */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFC4);                /* JSR -60(A6) -> $1234 */
        emit16(ctx, p, 0x2400);                                        /* MOVE.L D0,D2 */
        emit16(ctx, p, 0x2A7C); emit32(ctx, p, user_low);              /* MOVEA.L #user_low,A5 */
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFE2);                /* JSR -30(A6) -> $1111 */
        emit16(ctx, p, 0xD082);                                        /* ADD.L D2,D0 -> $2345 */
        emit16(ctx, p, 0x4E75);                                        /* RTS */
        m68k_write32_raw(ctx, low_vbr + M68K_VEC_LINEA, 0x33445566u);
        ctx->entry_point = code;
        LONG r3 = M68KEmu_Execute(ctx);
        ULONG slot = m68k_read32(ctx, low_vbr + M68K_VEC_LINEA);
        ULONG low = m68k_read32(ctx, M68K_VEC_LINEA);
        M68KEmu_DestroyContext(ctx);
        CHK(r3 == 0x2345 && slot == 0x33445566u && low == M68KEMU_RTE_ADDR,
            "guarded low-memory odd VBR Line-A borrow/restore failed");
    }

    /* 4. VBR 0xD8 puts the Line-A slot on the return stub at 0x100: the slot is
          not borrowed, the stub keeps its bytes, and what the core fetched after
          the Line-A entry is what memory holds. */
    {
        M68KEmuLibBase base = {};
        ULONG vbr1 = 0, vbr2 = 0, seen_slot = 0, code = 0;
        M68KEmuContext *ctx = setup(base, vbr1, vbr2, seen_slot, code);
        CHK(ctx, "case 4 setup failed");
        ctx->low_guard = FALSE;
        m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);         /* RTE */
        m68k_write16(ctx, M68KEMU_RTE_ADDR + 2, 0x4E71);     /* NOP */
        ctx->low_guard = TRUE;
        ULONG p = code;
        emit16(ctx, p, 0x4EAE); emit16(ctx, p, 0xFFC4);      /* JSR -60(A6) */
        emit16(ctx, p, 0x4E75);                              /* RTS */
        ULONG stub = m68k_read32(ctx, M68KEMU_RTE_ADDR);
        ctx->running = TRUE;
        bool fetched_memory = false;
        {
            AROSMoira cpu(ctx);
            cpu.setModel(Model::M68LC040);
            cpu.reset();
            cpu.setSR(0x2000);
            cpu.setVBR(0xD8);
            cpu.setA(6, ctx->m68k_sysbase);
            cpu.setA(7, ctx->stack_top - 64);
            cpu.engSetPC(code);
            cpu.execute();                                   /* JSR into the jump table */
            cpu.execute();                                   /* the Line-A entry */
            fetched_memory = cpu.getIRD() == m68k_read16(ctx, cpu.getPC0());
        }
        ULONG stub_after = m68k_read32(ctx, M68KEMU_RTE_ADDR);
        M68KEmu_DestroyContext(ctx);
        CHK(stub_after == stub && fetched_memory,
            "Line-A slot on the return stub was borrowed");
    }
    OK();
}

/* A program table below 0x400 with the low memory guard on, as in a real run:
   the exception hook's stubs must reach the slots the core reads, at an even
   and an odd VBR, and an empty slot must end in the fault report. */
static void t_low_vbr_vectors()
{
    TEST("VBR below 0x400 with the low memory guard: stubs reach the program's table");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    ULONG code = M68KEmu_HeapAlloc(ctx, 64, 0);
    CHK(code, "alloc failed");
    const ULONG table = 0x200;
    ULONG exit_at = code + 48;
    m68k_write16(ctx, exit_at, 0x4E71);               /* NOP sentinel */
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);      /* RTE */
    m68k_write16(ctx, M68KEMU_FAULT_STUB, 0x4E75);    /* RTS */

    auto run = [&](ULONG vbr, const UWORD *prog, size_t nwords, bool &faulted, ULONG &last_exc) -> ULONG {
        ctx->low_guard = FALSE;
        memset(ctx->mem + table, 0, 0x100);
        for (size_t i = 0; i < nwords; ++i)
            m68k_write16(ctx, code + static_cast<ULONG>(i) * 2, prog[i]);
        ctx->low_guard = TRUE;
        ctx->faulted = FALSE;
        ctx->last_exc = 0;
        ctx->running = TRUE;
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setSR(0x2000);
        ULONG sp = ctx->stack_top - 16;
        m68k_write32(ctx, sp, exit_at);
        cpu.setA(7, sp);
        cpu.engSetPC(code);
        for (int step = 0; step < 64 && !ctx->faulted; ++step)
        {
            ULONG pc = cpu.getPC0();
            if (pc == exit_at)
                break;
            if (pc == M68KEMU_FAULT_STUB)
            {
                ctx->faulted = TRUE;
                break;
            }
            cpu.execute();
        }
        faulted = ctx->faulted != FALSE;
        last_exc = ctx->last_exc;
        return cpu.getD(0);
    };

    const UWORD trap_prog[] = { 0x4E40, 0x4E75 };                         /* TRAP #0; RTS */
    const UWORD cpush_prog[] = { 0x7009, 0xF4F8, 0x5280, 0x4E75 };        /* MOVEQ #9,D0; CPUSHA BC; ADDQ.L #1,D0; RTS */
    /* MOVEQ #-1,D0; MOVEC from unsupported selector $808; ADDQ.L #7,D0; RTS */
    const UWORD movec_prog[] = { 0x70FF, 0x4E7A, 0x0808, 0x5E80, 0x4E75 };
    for (ULONG odd = 0; odd < 2; ++odd)
    {
        ULONG vbr = table | odd;
        bool faulted = false;
        ULONG last_exc = 0;
        run(vbr, trap_prog, 2, faulted, last_exc);
        CHK(faulted && last_exc == 32 && m68k_read32(ctx, table + 32 * 4) == M68KEMU_FAULT_STUB,
            "TRAP #0 with an empty low slot did not end in the fault report");
        ULONG d0 = run(vbr, cpush_prog, 4, faulted, last_exc);
        CHK(!faulted && d0 == 10 && m68k_read32(ctx, table + 11 * 4) == M68KEMU_RTE_ADDR,
            "CPUSHA with an empty low slot did not continue");
        d0 = run(vbr, movec_prog, 5, faulted, last_exc);
        CHK(!faulted && d0 == 7 && m68k_read32(ctx, table + 4 * 4) == M68KEMU_RTE_ADDR,
            "MOVEC with an empty low slot was not skipped");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

static void t_exec_task_final()
{
    TEST("Exec task: use supplied stack and enter finalPC");
    struct M68KEmuLibBase base = {};
    auto *ctx = M68KEmu_CreateContext(&base);
    CHK(ctx, "ctx null");
    ULONG code = M68KEmu_HeapAlloc(ctx, 16, 0);
    ULONG stack = M68KEmu_HeapAlloc(ctx, 256, 0);
    ULONG data = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    if (!code || !stack || !data)
    {
        M68KEmu_DestroyContext(ctx);
        NG("alloc failed");
    }

    /* Entry: MOVE.L 4(A7),D0; RTS. Final: MOVE.L D0,(A0); RTS. */
    const UWORD words[] = {0x202F, 4, 0x4E75, 0x2080, 0x4E75};
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(ctx, code + i * 2, words[i]);
    ULONG regs[15] = {};
    regs[8] = data;
    ULONG sp = stack + 230;
    const ULONG arg = 0x10203040;
    m68k_write32(ctx, sp, arg);

    M68KEmu_RunExecTask(ctx, code, 0, sp, regs);
    bool defaults = !ctx->faulted && !m68k_read32(ctx, data);
    M68KEmu_RunExecTask(ctx, code, code + 6, sp, regs);
    bool final = !ctx->faulted && m68k_read32(ctx, data) == arg && m68k_read32(ctx, sp) == arg;
    M68KEmu_DestroyContext(ctx);

    CHK(defaults && final, "expected finalPC to receive the entry's D0 from the supplied stack");
    OK();
}

int main()
{
    printf("m68kemu Moira execution tests\n");
    printf("=============================\n");
    t_exec_moveq_rts();
    t_exec_add();
    t_exec_divisions();
    t_exec_loop();
    t_exec_memory_access();
    t_custom_address_decode();
    t_exec_high_ram();
    t_custom_autovector();
    t_qblit_stop_return_sr();
    t_input_callback();
    t_mmu_off();
    t_mmu_user_privilege();
    t_mmu_movec_bank();
    t_mmu_movec_user();
    t_mmu_movec_preempted(false);
    t_mmu_movec_preempted(true);
    t_input_console_callback();
    t_input_message_callback();
    t_fline_after_040();
    t_odd_vbr_vectors();
    t_linea("Line-A handler between library calls", false, true);
    t_linea("Line-A handler with relocated VBR", true, true);
    t_linea("Line-A with the startup vector stops", false, false);
    t_linea("Line-A with an empty relocated vector stops", true, false);
    t_linea_vbr_supervisor();
    t_low_vbr_vectors();
    t_exec_task_final();
    printf("\n%d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
