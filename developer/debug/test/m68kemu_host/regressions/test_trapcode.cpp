/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Check task trap field ownership, exception frame and register state,
    vector precedence, chaining, callbacks and recursive faults.
*/
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
struct Screen;
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"
#include "test_trapcode_native.h"
#include <dos/dosextens.h>
#include <exec/tasks.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static unsigned g_checks = 0;
static unsigned g_failures = 0;
static std::vector<std::string> g_logs;

static void check(bool ok, const char *label)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failures;
        std::printf("FAIL: %s\n", label);
    }
}

#define M68KEMU_HOST_WITH_MOIRA
#define M68KEMU_HOST_CUSTOM_TASK_STATE
#define M68KEMU_HOST_CUSTOM_PROCESS_OF
#define M68KEMU_HOST_CUSTOM_TASK_SHADOW
#define m68k_log stub_m68k_log
#define shadow_register stub_shadow_register
#define shadow_sync stub_shadow_sync
#define shadow_find_layout stub_shadow_find_layout
#include "m68kemu_host_stubs.inc"
#undef m68k_log
#undef shadow_register
#undef shadow_sync
#undef shadow_find_layout

extern "C" {
void m68k_log(struct M68KEmuContext *, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_logs.emplace_back(buf);
}

ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }
}

/* m68kemu_memory.c sees shadow_register with C++ linkage here. */
ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type)
{
    return trapcode_shadow_register(ctx, m68k_addr, native, type);
}

#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"

namespace {

static constexpr ULONG EXEC_JT_START = 0x2000;
static constexpr ULONG EXEC_BASE = 0x2200;
static constexpr ULONG ENTRY_ADDR = 0x3000;
static constexpr ULONG HANDLER_ADDR = 0x3400;
static constexpr ULONG CHILD_ENTRY = 0x3A00;
static constexpr ULONG CHILD_HANDLER = 0x3C00;
static constexpr ULONG CB_ENTRY = 0x3E00;
static constexpr ULONG OWN_VEC_ADDR = 0x3F00;
static constexpr ULONG REC_COUNT_ADDR = 0x4FF0;
static constexpr ULONG OLD_TC_ADDR = 0x4FE0;
static constexpr ULONG CANARY_OUT_ADDR = 0x4FE4;
static constexpr ULONG OWN_VEC_COUNT_ADDR = 0x4FE8;
static constexpr ULONG REC_BUF_ADDR = 0x5000;
static constexpr ULONG CHILD_REC_COUNT_ADDR = 0x5FF0;
static constexpr ULONG CHILD_REC_BUF_ADDR = 0x6000;
static constexpr ULONG CUSTOM_VBR_ADDR = 0x7000;
static constexpr ULONG USER_STACK_TOP = 0xB800;
static constexpr ULONG CHILD_STACK_TOP = 0xD000;

static constexpr ULONG CANARY_VAL = 0x55AA1234u;

struct TrapRecord
{
    ULONG vector;
    ULONG handler_sr;
    ULONG stacked_sr;
    ULONG stacked_pc;
    ULONG format_word;
    ULONG fmt2_ia;
    ULONG usp;
    ULONG ssp;
};

static TrapRecord read_record(struct M68KEmuContext *ctx, ULONG buf_base, ULONG idx)
{
    ULONG base = buf_base + idx * 32;
    TrapRecord r = {};
    r.vector = m68k_read32(ctx, base + 0);
    r.handler_sr = m68k_read32(ctx, base + 4);
    r.stacked_sr = m68k_read32(ctx, base + 8);
    r.stacked_pc = m68k_read32(ctx, base + 12);
    r.format_word = m68k_read32(ctx, base + 16);
    r.fmt2_ia = m68k_read32(ctx, base + 20);
    r.usp = m68k_read32(ctx, base + 24);
    r.ssp = m68k_read32(ctx, base + 28);
    return r;
}

struct CodeBuf
{
    struct M68KEmuContext *ctx;
    ULONG pc;

    CodeBuf(struct M68KEmuContext *c, ULONG start) : ctx(c), pc(start) {}

    ULONG here() const { return pc; }

    void w16(u16 v)
    {
        m68k_write16(ctx, pc, v);
        pc += 2;
    }

    void w32(u32 v)
    {
        m68k_write32(ctx, pc, v);
        pc += 4;
    }

    ULONG emit_branch16(u16 op)
    {
        w16(op);
        ULONG disp_at = pc;
        w16(0);
        return disp_at;
    }

    void patch_branch16(ULONG disp_at, ULONG target)
    {
        int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(disp_at);
        m68k_write16(ctx, disp_at, static_cast<u16>(rel));
    }
};

static const struct M68KThunkEntry exec_findtask_thunks[] = {
    { 294, trapcode_thunk_FindTask },
};

static struct Process g_parent_proc;
static struct Process g_child_proc;

struct TestEnv
{
    struct M68KEmuLibBase base;
    struct M68KEmuContext *ctx = nullptr;

    TestEnv()
    {
        std::memset(&base, 0, sizeof(base));
        std::memset(&g_parent_proc, 0, sizeof(g_parent_proc));
        std::memset(&g_child_proc, 0, sizeof(g_child_proc));
        g_parent_proc.pr_Task.tc_Node.ln_Type = NT_PROCESS;
        g_child_proc.pr_Task.tc_Node.ln_Type = NT_PROCESS;
        g_parent_proc.pr_Task.tc_TrapCode = reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD1111u));
        g_parent_proc.pr_Task.tc_TrapData = reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD2222u));
        g_child_proc.pr_Task.tc_TrapCode = reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD3333u));
        g_child_proc.pr_Task.tc_TrapData = reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD4444u));

        m68kemu_host_task = &g_parent_proc.pr_Task;
        g_logs.clear();
        trapcode_set_dirty_heap(0);

        ctx = M68KEmu_CreateContext(&base);
        check(ctx != nullptr, "create context");
        if (!ctx)
            return;

        ctx->m68k_sysbase = EXEC_BASE;
        ctx->entry_point = ENTRY_ADDR;
        ctx->emu_task = &g_parent_proc.pr_Task;
        std::snprintf(ctx->program_name, sizeof(ctx->program_name), "trapcode-test");

        /* Register FindTask(-294) on our program ExecBase jump table. */
        ctx->num_libs = 1;
        ctx->libs[0].m68k_addr = EXEC_BASE;
        ctx->libs[0].jt_start = EXEC_JT_START;
        ctx->libs[0].num_vectors = (EXEC_BASE - EXEC_JT_START) / M68K_JT_SLOT_SIZE;
        ctx->libs[0].thunks = exec_findtask_thunks;
        ctx->libs[0].num_thunks = 1;
        m68k_write16(ctx, EXEC_BASE - 294, 0xA000);

        /* Project ExecBase (including TaskTrapCode) and the root Process. */
        trapcode_initial_execbase_projection(ctx, EXEC_BASE);
    }

    ~TestEnv()
    {
        if (ctx)
            M68KEmu_DestroyContext(ctx);
    }

    void init_vectors()
    {
        m68k_write16(ctx, M68KEMU_RTE_ADDR, M68K_OP_RTE);
        m68k_write16(ctx, M68KEMU_FAULT_STUB, 0xA0FF);
        m68k_write32(ctx, M68K_VEC_LINEA, M68KEMU_RTE_ADDR);
        for (unsigned v = 2; v < 48; v++)
            if (v != 10)
                m68k_write32(ctx, v * 4, M68KEMU_FAULT_STUB);
    }
};

/* Build a general-purpose supervisor trap handler that records the vector,
   handler SR, stacked SR, stacked PC, format word, format-2 IA, USP and SSP.
   - Vectors 4 (ILLEGAL) and 11 (LINEF): advance stacked PC by +2 and RTE.
   - Vector 8 (PRIVILEGE): if recovery_label != 0 and count == recovery_on_count,
     drop the vector + format-0 frame and build a custom user-mode format-0
     frame jumping to recovery_label; otherwise advance stacked PC by +2 and RTE.
   - Vector 36 (TRAP #4): set S=1 in stacked SR so caller returns to supervisor.
   - Vectors 5 (DIV0), 6 (CHK), 7 (TRAPV), 35 (TRAP #3): RTE directly. */
static void emit_trap_handler(struct M68KEmuContext *ctx, ULONG addr,
                              ULONG count_addr, ULONG buf_addr,
                              ULONG recovery_label, ULONG recovery_on_count)
{
    CodeBuf c(ctx, addr);

    /* movem.l d0-d1/a0-a1,-(sp) */
    c.w16(0x48E7); c.w16(0xC0C0);
    /* move.l 16(sp),d0  (vector number) */
    c.w16(0x202F); c.w16(0x0010);
    /* move.l (count_addr).l,d1 ; addq.l #1,(count_addr).l */
    c.w16(0x2239); c.w32(count_addr);
    c.w16(0x52B9); c.w32(count_addr);
    /* lsl.l #5,d1 ; movea.l #buf_addr,a1 ; adda.l d1,a1 */
    c.w16(0xEB89);
    c.w16(0x227C); c.w32(buf_addr);
    c.w16(0xD3C1);
    /* [0] vector */
    c.w16(0x22C0);
    /* [4] handler SR */
    c.w16(0x7200); c.w16(0x40C1); c.w16(0x22C1);
    /* [8] stacked SR: 20(sp) */
    c.w16(0x7200); c.w16(0x322F); c.w16(0x0014); c.w16(0x22C1);
    /* [12] stacked PC: 22(sp) */
    c.w16(0x22EF); c.w16(0x0016);
    /* [16] format/vector word: 26(sp) */
    c.w16(0x7200); c.w16(0x322F); c.w16(0x001A); c.w16(0x22C1);
    /* [20] format-2 instruction address: 28(sp) */
    c.w16(0x22EF); c.w16(0x001C);
    /* [24] USP via MOVE.L USP,A0 */
    c.w16(0x4E68); c.w16(0x22C8);
    /* [28] SSP at handler entry: lea 16(sp),a0 */
    c.w16(0x41EF); c.w16(0x0010); c.w16(0x22C8);

    /* Dispatch resume action by vector in D0. */
    /* cmpi.l #4,d0 ; beq.w L_skip2 */
    c.w16(0x0C80); c.w32(4);
    ULONG br_vec4 = c.emit_branch16(0x6700);
    /* cmpi.l #11,d0 ; beq.w L_skip2 */
    c.w16(0x0C80); c.w32(11);
    ULONG br_vec11 = c.emit_branch16(0x6700);
    /* cmpi.l #48,d0 ; beq.w L_skip4 */
    c.w16(0x0C80); c.w32(48);
    ULONG br_vec48 = c.emit_branch16(0x6700);
    /* cmpi.l #8,d0 ; beq.w L_vec8 */
    c.w16(0x0C80); c.w32(8);
    ULONG br_vec8 = c.emit_branch16(0x6700);
    /* cmpi.l #36,d0 ; beq.w L_vec36 */
    c.w16(0x0C80); c.w32(36);
    ULONG br_vec36 = c.emit_branch16(0x6700);
    /* bra.w L_rte */
    ULONG br_default = c.emit_branch16(0x6000);

    /* L_vec8: check whether to take the custom recovery-frame return. */
    ULONG l_vec8 = c.here();
    ULONG br_priv_skip2 = 0;
    if (recovery_label != 0)
    {
        /* move.l (count_addr).l,d1 ; cmpi.l #recovery_on_count,d1 ; bne.w L_skip2 */
        c.w16(0x2239); c.w32(count_addr);
        c.w16(0x0C81); c.w32(recovery_on_count);
        br_priv_skip2 = c.emit_branch16(0x6600);
        /* Drop saved regs, vector long and 8-byte format-0 frame, then build a
           fresh format-0 user-mode frame jumping to recovery_label. */
        c.w16(0x4CDF); c.w16(0x0303);       /* movem.l (sp)+,d0-d1/a0-a1 */
        c.w16(0x4FEF); c.w16(0x000C);       /* lea 12(sp),sp */
        c.w16(0x4267);                      /* clr.w -(sp)       (format 0) */
        c.w16(0x2F3C); c.w32(recovery_label); /* move.l #label,-(sp) (PC) */
        c.w16(0x3F3C); c.w16(0x0000);       /* move.w #$0000,-(sp) (user SR) */
        c.w16(0x4E73);                      /* rte */
    }

    /* L_skip2: addq.l #2,22(sp) ; bra.w L_rte */
    ULONG l_skip2 = c.here();
    c.w16(0x54AF); c.w16(0x0016);
    ULONG br_from_skip2 = c.emit_branch16(0x6000);

    /* L_skip4: addq.l #4,22(sp) ; bra.w L_rte */
    ULONG l_skip4 = c.here();
    c.w16(0x58AF); c.w16(0x0016);
    ULONG br_from_skip4 = c.emit_branch16(0x6000);

    /* L_vec36: ori.w #$2000,20(sp) ; fall through to L_rte */
    ULONG l_vec36 = c.here();
    c.w16(0x006F); c.w16(0x2000); c.w16(0x0014);

    /* L_rte: movem.l (sp)+,d0-d1/a0-a1 ; addq.l #4,sp ; rte */
    ULONG l_rte = c.here();
    c.w16(0x4CDF); c.w16(0x0303);
    c.w16(0x588F);
    c.w16(0x4E73);

    c.patch_branch16(br_vec4, l_skip2);
    c.patch_branch16(br_vec11, l_skip2);
    c.patch_branch16(br_vec48, l_skip4);
    c.patch_branch16(br_vec8, l_vec8);
    c.patch_branch16(br_vec36, l_vec36);
    c.patch_branch16(br_default, l_rte);
    c.patch_branch16(br_from_skip2, l_rte);
    c.patch_branch16(br_from_skip4, l_rte);
    if (br_priv_skip2)
        c.patch_branch16(br_priv_skip2, l_skip2);
}

static bool has_fault_log()
{
    for (const auto &s : g_logs)
        if (s.find("unhandled exception") != std::string::npos)
            return true;
    return false;
}

/* Group 1: shadow preservation across FindTask()/m68k_process_of() refreshes,
   dirty heap initialization, and isolation from native struct Task. */
static void test_shadow_preservation()
{
    unsigned before = g_failures;

    check(!trapcode_task_row_has(M68K_TC_TRAPDATA), "Task layout has no row for tc_TrapData");
    check(!trapcode_task_row_has(M68K_TC_TRAPCODE), "Task layout has no row for tc_TrapCode");
    check(!trapcode_execbase_row_has(M68K_EXECBASE_TASKTRAPCODE),
          "ExecBase layout has no row for TaskTrapCode");

    TestEnv env;
    if (!env.ctx)
        return;
    struct M68KEmuContext *ctx = env.ctx;

    /* Re-run ExecBase + root Process projection on dirty (0xA5) memory. */
    ctx->m68k_proc = 0;
    ctx->num_shadows = 0;
    std::memset(ctx->mem + EXEC_BASE, 0xA5, M68K_SIZEOF_EXECBASE);
    trapcode_set_dirty_heap(1);
    trapcode_initial_execbase_projection(ctx, EXEC_BASE);
    ULONG root = ctx->m68k_proc;
    check(root != 0, "root Process projected on dirty heap");
    check(m68k_read32(ctx, root + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
          "fresh root tc_TrapCode starts at M68KEMU_FAULT_STUB on dirty heap");
    check(m68k_read32(ctx, root + M68K_TC_TRAPDATA) == 0, "fresh root tc_TrapData starts at 0 on dirty heap");
    check(m68k_read32(ctx, EXEC_BASE + M68K_EXECBASE_TASKTRAPCODE) == M68KEMU_FAULT_STUB,
          "ExecBase->TaskTrapCode starts at M68KEMU_FAULT_STUB");
    check(trapcode_process_of(ctx, &g_parent_proc.pr_Task) == root &&
          m68k_read32(ctx, root + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
          "default root tc_TrapCode survives m68k_process_of refresh");

    /* The program writes tc_TrapCode and tc_TrapData; FindTask() refresh must preserve both. */
    m68k_write32(ctx, root + M68K_TC_TRAPCODE, HANDLER_ADDR);
    m68k_write32(ctx, root + M68K_TC_TRAPDATA, 0x00CAFE01u);
    ULONG again = trapcode_process_of(ctx, &g_parent_proc.pr_Task);
    check(again == root, "root FindTask refresh preserves program identity");
    check(m68k_read32(ctx, root + M68K_TC_TRAPCODE) == HANDLER_ADDR,
          "root tc_TrapCode survives m68k_process_of refresh");
    check(m68k_read32(ctx, root + M68K_TC_TRAPDATA) == 0x00CAFE01u,
          "root tc_TrapData survives m68k_process_of refresh");
    check(g_parent_proc.pr_Task.tc_TrapCode == reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD1111u)),
          "native parent tc_TrapCode is never overwritten by program write");
    check(g_parent_proc.pr_Task.tc_TrapData == reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD2222u)),
          "native parent tc_TrapData is never overwritten by program write");

    /* Fresh child shadow starts at the fault stub and keeps its own values. */
    ULONG child = trapcode_process_of(ctx, &g_child_proc.pr_Task);
    check(child != 0 && child != root, "child gets distinct program shadow");
    check(m68k_read32(ctx, child + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
          "fresh child tc_TrapCode starts at M68KEMU_FAULT_STUB");
    check(trapcode_process_of(ctx, &g_child_proc.pr_Task) == child &&
          m68k_read32(ctx, child + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
          "default child tc_TrapCode survives m68k_process_of refresh");
    check(m68k_read32(ctx, child + M68K_TC_TRAPDATA) == 0, "fresh child tc_TrapData starts at 0");
    m68k_write32(ctx, child + M68K_TC_TRAPCODE, CHILD_HANDLER);
    m68k_write32(ctx, child + M68K_TC_TRAPDATA, 0x00BEEF02u);
    check(trapcode_process_of(ctx, &g_child_proc.pr_Task) == child, "child refresh keeps identity");
    check(m68k_read32(ctx, child + M68K_TC_TRAPCODE) == CHILD_HANDLER,
          "child tc_TrapCode survives m68k_process_of refresh");
    check(m68k_read32(ctx, child + M68K_TC_TRAPDATA) == 0x00BEEF02u,
          "child tc_TrapData survives m68k_process_of refresh");
    check(m68k_read32(ctx, root + M68K_TC_TRAPCODE) == HANDLER_ADDR,
          "child refresh leaves parent tc_TrapCode intact");
    check(g_child_proc.pr_Task.tc_TrapCode == reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD3333u)),
          "native child tc_TrapCode is never overwritten by program write");
    check(g_child_proc.pr_Task.tc_TrapData == reinterpret_cast<APTR>(static_cast<uintptr_t>(0xDEAD4444u)),
          "native child tc_TrapData is never overwritten by program write");

    std::printf("GROUP shadow-preservation: %u failed\n", g_failures - before);
}

/* Group 3: all six required integer exceptions, FindTask() call inside program,
   MOVE USP,An in handler, and both supervisor recovery patterns. */
static void test_six_exceptions_and_recovery()
{
    unsigned before = g_failures;
    TestEnv env;
    if (!env.ctx)
        return;
    struct M68KEmuContext *ctx = env.ctx;

    CodeBuf c(ctx, ENTRY_ADDR);
    /* moveq #0,d7 */
    c.w16(0x7E00);
    /* Read ThisTask from A6->ThisTask (276), save old tc_TrapCode, install handler. */
    /* movea.l 276(a6),a0 */
    c.w16(0x206E); c.w16(0x0114);
    /* move.l 50(a0),(OLD_TC_ADDR).l */
    c.w16(0x23E8); c.w16(M68K_TC_TRAPCODE); c.w32(OLD_TC_ADDR);
    /* move.l #HANDLER_ADDR,50(a0) */
    c.w16(0x217C); c.w32(HANDLER_ADDR); c.w16(M68K_TC_TRAPCODE);
    /* move.l #$12345678,46(a0) */
    c.w16(0x217C); c.w32(0x12345678u); c.w16(M68K_TC_TRAPDATA);
    /* Call FindTask(NULL) through Line-A thunk: verifies both that Line-A does
       not trigger tc_TrapCode and that FindTask() does not clobber tc_TrapCode. */
    c.w16(0x93C9);                      /* suba.l a1,a1 */
    c.w16(0x4EAE); c.w16(0xFEDA);       /* jsr -294(a6) */

    /* 1. Divide by zero (vector 5, format 2) */
    c.w16(0x702A);                      /* moveq #42,d0 */
    ULONG pc_div0 = c.here();
    c.w16(0x80FC); c.w16(0x0000);       /* divu.w #0,d0 (4B) */
    ULONG pc_after_div0 = c.here();
    c.w16(0x5287);                      /* addq.l #1,d7 */

    /* 2. CHK (vector 6, format 2) */
    c.w16(0x70FF);                      /* moveq #-1,d0 */
    ULONG pc_chk = c.here();
    c.w16(0x41BC); c.w16(0x0005);       /* chk.w #5,d0 (4B) */
    ULONG pc_after_chk = c.here();
    c.w16(0x5287);                      /* addq.l #1,d7 */

    /* 3. TRAPV (vector 7, format 2) */
    c.w16(0x44FC); c.w16(0x0002);       /* move.w #2,ccr (V=1) */
    ULONG pc_trapv = c.here();
    c.w16(0x4E76);                      /* trapv (2B) */
    ULONG pc_after_trapv = c.here();
    c.w16(0x5287);                      /* addq.l #1,d7 */

    /* 4. TRAP #3 (vector 35, format 0) */
    c.w16(0x4E43);                      /* trap #3 (2B) */
    ULONG pc_after_trap3 = c.here();
    c.w16(0x5287);                      /* addq.l #1,d7 */

    /* 5. Illegal instruction (vector 4, format 0) */
    ULONG pc_illegal = c.here();
    c.w16(0x4AFC);                      /* illegal (2B) */
    c.w16(0x5287);                      /* addq.l #1,d7 */

    /* 6. Privilege violation from user mode (vector 8, format 0):
       Set a known USP, drop to user mode, push canary, test patch+RTE (6a)
       and custom recovery-frame RTE to recovery_label (6b). */
    c.w16(0x207C); c.w32(USER_STACK_TOP); /* movea.l #USER_STACK_TOP,a0 */
    c.w16(0x4E60);                        /* move.l a0,usp */
    c.w16(0x027C); c.w16(0xDFFF);         /* andi.w #$DFFF,sr (enter user mode) */
    c.w16(0x2F3C); c.w32(CANARY_VAL);     /* move.l #CANARY_VAL,-(sp) (USP-4) */
    ULONG pc_priv1 = c.here();
    c.w16(0x4E73);                        /* rte in user mode -> privilege (2B) */
    c.w16(0x5287);                        /* addq.l #1,d7 */
    ULONG pc_priv2 = c.here();
    c.w16(0x4E73);                        /* second privilege -> custom recovery */
    c.w16(0x2E3C); c.w32(0xBAD00000u);    /* poison: must be skipped by recovery */
    ULONG recovery_label = c.here();
    c.w16(0x2C1F);                        /* move.l (sp)+,d6 (pop user canary) */
    c.w16(0x23C6); c.w32(CANARY_OUT_ADDR); /* move.l d6,(CANARY_OUT_ADDR).l */
    c.w16(0x5287);                        /* addq.l #1,d7 */
    c.w16(0x4E44);                        /* trap #4 -> restore supervisor mode */
    c.w16(0x2007);                        /* move.l d7,d0 */
    c.w16(0x4E75);                        /* rts */

    emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, recovery_label, 7);

    LONG rc = M68KEmu_Execute(ctx);
    check(!ctx->faulted, "six-exception program completed without faulting");
    check(rc == 7, "program reached all seven resume/recovery checkpoints (D0 == 7)");
    check(m68k_read32(ctx, OLD_TC_ADDR) == M68KEMU_FAULT_STUB,
          "program initially read M68KEMU_FAULT_STUB in tc_TrapCode");
    check(m68k_read32(ctx, CANARY_OUT_ADDR) == CANARY_VAL,
          "user-mode recovery preserved USP and user stack canary");
    check(m68k_read32(ctx, REC_COUNT_ADDR) == 8, "handler recorded 8 traps (6 cases + recovery + trap #4)");

    if (m68k_read32(ctx, REC_COUNT_ADDR) >= 8)
    {
        TrapRecord r0 = read_record(ctx, REC_BUF_ADDR, 0);
        check(r0.vector == 5 && r0.format_word == 0x2014 && r0.stacked_pc == pc_after_div0 &&
              r0.fmt2_ia == pc_div0 && (r0.handler_sr & 0x2000) != 0,
              "DIVU #0: vec 5, format 0x2014, next PC, IA, supervisor handler");

        TrapRecord r1 = read_record(ctx, REC_BUF_ADDR, 1);
        check(r1.vector == 6 && r1.format_word == 0x2018 && r1.stacked_pc == pc_after_chk &&
              r1.fmt2_ia == pc_chk && (r1.handler_sr & 0x2000) != 0,
              "CHK: vec 6, format 0x2018, next PC, IA, supervisor handler");

        TrapRecord r2 = read_record(ctx, REC_BUF_ADDR, 2);
        check(r2.vector == 7 && r2.format_word == 0x201C && r2.stacked_pc == pc_after_trapv &&
              r2.fmt2_ia == pc_trapv && (r2.handler_sr & 0x2000) != 0,
              "TRAPV: vec 7, format 0x201C, next PC, IA, supervisor handler");

        TrapRecord r3 = read_record(ctx, REC_BUF_ADDR, 3);
        check(r3.vector == 35 && r3.format_word == 0x008C && r3.stacked_pc == pc_after_trap3 &&
              (r3.handler_sr & 0x2000) != 0,
              "TRAP #3: vec 35, format 0x008C, next PC, supervisor handler");

        TrapRecord r4 = read_record(ctx, REC_BUF_ADDR, 4);
        check(r4.vector == 4 && r4.format_word == 0x0010 && r4.stacked_pc == pc_illegal &&
              (r4.handler_sr & 0x2000) != 0,
              "ILLEGAL: vec 4, format 0x0010, faulting PC, supervisor handler");

        TrapRecord r5 = read_record(ctx, REC_BUF_ADDR, 5);
        check(r5.vector == 8 && r5.format_word == 0x0020 && r5.stacked_pc == pc_priv1 &&
              (r5.handler_sr & 0x2000) != 0 && (r5.stacked_sr & 0x2000) == 0 &&
              r5.usp == USER_STACK_TOP - 4 && r5.ssp != r5.usp,
              "PRIVILEGE (patch+RTE): vec 8, format 0x0020, user stacked SR, MOVE USP,An exact");

        TrapRecord r6 = read_record(ctx, REC_BUF_ADDR, 6);
        check(r6.vector == 8 && r6.format_word == 0x0020 && r6.stacked_pc == pc_priv2 &&
              (r6.handler_sr & 0x2000) != 0 && (r6.stacked_sr & 0x2000) == 0 &&
              r6.usp == USER_STACK_TOP - 4,
              "PRIVILEGE (custom recovery): vec 8, format 0x0020, user stacked SR, USP intact");

        TrapRecord r7 = read_record(ctx, REC_BUF_ADDR, 7);
        check(r7.vector == 36 && (r7.stacked_sr & 0x2000) == 0 && r7.usp == USER_STACK_TOP,
              "after custom recovery, program was running in user mode with restored USP");
    }

    std::printf("GROUP six-exceptions: %u failed\n", g_failures - before);
}

/* Group 4: willExecute special cases (MOVEC skip, 68040 CINV), unconsumed
   Line-F after CINV, and program-owned VBR vectors taking precedence. */
static void test_special_cases_and_linef()
{
    unsigned before = g_failures;
    TestEnv env;
    if (!env.ctx)
        return;
    struct M68KEmuContext *ctx = env.ctx;
    env.init_vectors();
    m68k_ts_main(ctx);
    m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
    emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);

    /* Custom VBR vector 35 handler: addq.l #1,(OWN_VEC_COUNT_ADDR).l ; rte */
    {
        CodeBuf v(ctx, OWN_VEC_ADDR);
        v.w16(0x52B9); v.w32(OWN_VEC_COUNT_ADDR);
        v.w16(0x4E73);
    }
    m68k_write32(ctx, CUSTOM_VBR_ADDR + 35 * 4, OWN_VEC_ADDR);

    CodeBuf c(ctx, ENTRY_ADDR);
    c.w16(0x702A);                      /* moveq #42,d0 */
    c.w16(0x4E7A); c.w16(0x0808);       /* MOVEC $808,D0: unsupported, skips and clears D0 */
    c.w16(0xF418);                      /* cinva nc -> emulated by emulate040 */
    c.w16(0x4E71);                      /* nop */
    ULONG pc_linef = c.here();
    c.w16(0xFA00);                      /* unconsumed Line-F (cpID=5) -> must hit tc_TrapCode (vec 11) */
    c.w16(0x203C); c.w32(CUSTOM_VBR_ADDR); /* move.l #CUSTOM_VBR_ADDR,d0 */
    c.w16(0x4E7B); c.w16(0x0801);       /* movec d0,vbr */
    c.w16(0x4E43);                      /* trap #3 -> custom VBR vector, NOT tc_TrapCode */
    ULONG pc_div0 = c.here();
    c.w16(0x80FC); c.w16(0x0000);       /* divu.w #0,d0 -> VBR[5]==0 -> fault stub -> tc_TrapCode */
    ULONG pc_after_div0 = c.here();
    c.w16(0x7055);                      /* moveq #$55,d0 */
    c.w16(0x4E75);                      /* rts */

    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    m68k_write32(ctx, 0, ctx->stack_top);
    m68k_write32(ctx, 4, ENTRY_ADDR);
    cpu.reset();
    m68k_write32(ctx, 4, EXEC_BASE);
    cpu.setSR(0x2000);
    u32 sp = cpu.getA(7) - 4;
    m68k_write32(ctx, sp, SENTINEL_ADDR);
    cpu.setA(7, sp);
    ctx->running = TRUE;
    ctx->low_guard = TRUE;

    /* Bounded step budget prevents an infinite RTE loop on master if CINV left
       vector 11 pointing at M68KEMU_RTE_ADDR. */
    unsigned steps = 0;
    while (ctx->running && !ctx->faulted && steps < 400)
    {
        cpu.execute();
        steps++;
    }

    check(!ctx->running && !ctx->faulted && steps < 400,
          "special-cases program finished cleanly without looping or faulting");
    check(cpu.getD(0) == 0x55, "program reached end marker after MOVEC, CINV, Line-F and VBR cases");
    check(m68k_read32(ctx, OWN_VEC_COUNT_ADDR) == 1,
          "program-owned VBR vector 35 ran instead of tc_TrapCode");
    check(m68k_read32(ctx, REC_COUNT_ADDR) == 2,
          "MOVEC and CINV bypassed tc_TrapCode; unconsumed Line-F and VBR[5]==0 entered it");
    if (m68k_read32(ctx, REC_COUNT_ADDR) >= 2)
    {
        TrapRecord lf = read_record(ctx, REC_BUF_ADDR, 0);
        check(lf.vector == 11 && lf.format_word == 0x002C && lf.stacked_pc == pc_linef,
              "unconsumed Line-F after CINV delivered vec 11, format 0x002C, faulting PC");
        TrapRecord dz = read_record(ctx, REC_BUF_ADDR, 1);
        check(dz.vector == 5 && dz.format_word == 0x2014 && dz.stacked_pc == pc_after_div0 &&
              dz.fmt2_ia == pc_div0,
              "unowned vector 5 in custom VBR delivered vec 5 to tc_TrapCode");
    }

    std::printf("GROUP special-cases: %u failed\n", g_failures - before);
}

/* Group 5: default trap stub, save/install/restore old trap code, and invalid
   tc_TrapCode addresses all end with the fault report. */
static void test_no_handler_restore_and_invalid()
{
    unsigned before = g_failures;

    /* The default trap stub is still installed. */
    {
        TestEnv env;
        if (env.ctx)
        {
            CodeBuf c(env.ctx, ENTRY_ADDR);
            c.w16(0x702A);
            c.w16(0x80FC); c.w16(0x0000);   /* divu.w #0,d0 */
            c.w16(0x4E75);
            M68KEmu_Execute(env.ctx);
            check(env.ctx->faulted == TRUE, "default trap stub: exception sets faulted");
            check(env.ctx->last_exc == 5, "default trap stub: last_exc records DIV0 (5)");
            check(has_fault_log(), "default trap stub: unhandled exception logged");
        }
    }

    /* Save the default stub, catch TRAP #3, then restore the stub and fault. */
    {
        TestEnv env;
        if (env.ctx)
        {
            emit_trap_handler(env.ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);
            CodeBuf c(env.ctx, ENTRY_ADDR);
            c.w16(0x206E); c.w16(0x0114);                     /* movea.l 276(a6),a0 */
            c.w16(0x23E8); c.w16(M68K_TC_TRAPCODE); c.w32(OLD_TC_ADDR);
            c.w16(0x217C); c.w32(HANDLER_ADDR); c.w16(M68K_TC_TRAPCODE);
            c.w16(0x4E43);                                    /* trap #3 -> caught */
            c.w16(0x2179); c.w32(OLD_TC_ADDR); c.w16(M68K_TC_TRAPCODE); /* restore old */
            c.w16(0x4E43);                                    /* trap #3 -> must fault */
            c.w16(0x4E75);
            M68KEmu_Execute(env.ctx);
            check(m68k_read32(env.ctx, REC_COUNT_ADDR) == 1,
                  "save/restore: first TRAP #3 caught before restoring old tc_TrapCode");
            check(env.ctx->faulted == TRUE && has_fault_log(),
                  "save/restore: restoring saved tc_TrapCode gives fault report again");
            check(env.ctx->last_exc == 32,
                  "save/restore: last_exc records TRAP exception (32)");
        }
    }

    /* 4c: odd or out-of-bounds tc_TrapCode falls back to fault report */
    for (ULONG bad_addr : { HANDLER_ADDR + 1, 0x7FFF0000u })
    {
        TestEnv env;
        if (env.ctx)
        {
            m68k_write32(env.ctx, env.ctx->m68k_proc + M68K_TC_TRAPCODE, bad_addr);
            CodeBuf c(env.ctx, ENTRY_ADDR);
            c.w16(0x4E43);
            c.w16(0x4E75);
            M68KEmu_Execute(env.ctx);
            check(env.ctx->faulted == TRUE && has_fault_log(),
                  (bad_addr & 1) ? "odd tc_TrapCode falls back to fault report"
                                 : "out-of-bounds tc_TrapCode falls back to fault report");
        }
    }

    std::printf("GROUP no-handler-and-restore: %u failed\n", g_failures - before);
}

/* Group 6: child task isolation (both directions), call68k inheritance of
   the caller's tc_TrapCode, and input callback CPU rejection. */
static void test_child_call68k_and_input_cpu()
{
    unsigned before = g_failures;

    /* 5a: child sets tc_TrapCode, parent keeps the fault stub. Child catches its own
       exceptions (including a privilege violation in user mode); parent's
       exception is NOT caught by child's handler. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            env.init_vectors();
            m68k_ts_main(ctx);
            ULONG child_shadow = trapcode_process_of(ctx, &g_child_proc.pr_Task);
            check(child_shadow != 0, "5a: child shadow created");
            m68k_write32(ctx, child_shadow + M68K_TC_TRAPCODE, CHILD_HANDLER);
            check(m68k_read32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
                  "5a: parent tc_TrapCode stays at M68KEMU_FAULT_STUB");

            emit_trap_handler(ctx, CHILD_HANDLER, CHILD_REC_COUNT_ADDR, CHILD_REC_BUF_ADDR, 0, 0);
            {
                CodeBuf c(ctx, CHILD_ENTRY);
                c.w16(0x702A);
                c.w16(0x80FC); c.w16(0x0000);   /* divu.w #0,d0 -> vec 5 */
                c.w16(0x027C); c.w16(0xDFFF);   /* drop to user mode */
                c.w16(0x4E73);                  /* rte in user mode -> vec 8 */
                c.w16(0x4E44);                  /* trap #4 -> supervisor mode */
                c.w16(0x7042);                  /* moveq #$42,d0 */
                c.w16(0x4E75);                  /* rts */
            }

            ULONG regs[15] = {};
            regs[14] = EXEC_BASE;
            m68kemu_host_task = &g_child_proc.pr_Task;
            m68k_gil_obtain(ctx);
            ULONG child_rc = M68KEmu_RunTask(ctx, CHILD_ENTRY, CHILD_STACK_TOP, regs);
            m68k_gil_release(ctx);

            check(!ctx->faulted && child_rc == 0x42,
                  "5a: child caught its own DIV0 and user-mode privilege violation");
            check(m68k_read32(ctx, CHILD_REC_COUNT_ADDR) == 3,
                  "5a: child handler ran for vec 5, vec 8 and vec 36");
            if (m68k_read32(ctx, CHILD_REC_COUNT_ADDR) >= 2)
            {
                TrapRecord priv = read_record(ctx, CHILD_REC_BUF_ADDR, 1);
                check(priv.vector == 8 && (priv.stacked_sr & 0x2000) == 0,
                      "5a: child handler saw the privilege violation raised in user mode");
            }

            /* Now run parent (tc_TrapCode at the fault stub) while child's tc_TrapCode is still set. */
            m68kemu_host_task = &g_parent_proc.pr_Task;
            {
                CodeBuf c(ctx, ENTRY_ADDR);
                c.w16(0x702A);
                c.w16(0x80FC); c.w16(0x0000);   /* divu.w #0,d0 */
                c.w16(0x4E75);
            }
            M68KEmu_Execute(ctx);
            check(ctx->faulted == TRUE && has_fault_log(),
                  "5a: child tc_TrapCode does NOT catch parent's exception");
            check(m68k_read32(ctx, CHILD_REC_COUNT_ADDR) == 3,
                  "5a: child handler count unchanged when parent faulted");
        }
    }

    /* 5b: parent sets tc_TrapCode, child keeps the fault stub. Child's exception must
       NOT be caught by parent's handler. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            env.init_vectors();
            m68k_ts_main(ctx);
            ULONG child_shadow = trapcode_process_of(ctx, &g_child_proc.pr_Task);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
            check(child_shadow && m68k_read32(ctx, child_shadow + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
                  "5b: child tc_TrapCode is M68KEMU_FAULT_STUB while parent has handler");
            emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);
            {
                CodeBuf c(ctx, CHILD_ENTRY);
                c.w16(0x702A);
                c.w16(0x80FC); c.w16(0x0000);
                c.w16(0x4E75);
            }
            ULONG regs[15] = {};
            m68kemu_host_task = &g_child_proc.pr_Task;
            m68k_gil_obtain(ctx);
            M68KEmu_RunTask(ctx, CHILD_ENTRY, CHILD_STACK_TOP, regs);
            m68k_gil_release(ctx);
            check(ctx->faulted == TRUE && has_fault_log(),
                  "5b: parent tc_TrapCode does NOT catch child's exception");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == 0,
                  "5b: parent handler never ran for child's fault");
        }
    }

    /* 5c & 5d: call68k inherits the caller's tc_TrapCode; input handler CPU
       (ts == nullptr) never enters tc_TrapCode and stays a failure. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            env.init_vectors();
            m68k_ts_main(ctx);
            ctx->running = TRUE;
            ctx->low_guard = TRUE;
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
            emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);
            {
                CodeBuf c(ctx, CB_ENTRY);
                c.w16(0x4E43);      /* trap #3 -> vec 35 */
                c.w16(0x7077);      /* moveq #$77,d0 */
                c.w16(0x4E75);      /* rts */
            }

            AROSMoira outer(ctx);
            outer.setModel(Model::M68LC040);
            outer.reset();
            outer.setSR(0x2000);
            outer.setA(7, ctx->stack_top - 64);

            ULONG regs[15] = {};
            m68k_gil_obtain(ctx);
            ULONG cb_rc = M68KEmu_Call68k(ctx, &outer, CB_ENTRY, regs);
            m68k_gil_release(ctx);
            check(!ctx->faulted && cb_rc == 0x77,
                  "5c: call68k callback used caller's tc_TrapCode and returned cleanly");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == 1,
                  "5c: call68k callback recorded one trap");
            if (m68k_read32(ctx, REC_COUNT_ADDR) >= 1)
            {
                TrapRecord r = read_record(ctx, REC_BUF_ADDR, 0);
                check(r.vector == 35, "5c: call68k handler saw vector 35");
            }

            /* 5d: input callback CPU (ts == nullptr) must fail, not dispatch tc_TrapCode */
            ULONG before_input = m68k_read32(ctx, REC_COUNT_ADDR);
            check(M68KEmu_PrepareInputCallback(ctx) == TRUE, "5d: prepared input callback CPU");
            ULONG input_res = 0;
            BOOL ok = M68KEmu_CallInputCallback(ctx, CB_ENTRY, regs, &input_res);
            check(ok == FALSE, "5d: input callback CPU fails on CPU exception");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == before_input,
                  "5d: input callback CPU never entered tc_TrapCode");
            M68KEmu_FreeInputCallback(ctx);
            M68KEmu_FreeNestCpus(ctx, m68k_ts(ctx));
        }
    }

    std::printf("GROUP isolation-and-contexts: %u failed\n", g_failures - before);
}

/* Group 7: chaining to the default tc_TrapCode lands on M68KEMU_FAULT_STUB
   with the original vector and PC (not address 0), and explicit 0 still faults. */
static void test_default_trapcode_chaining()
{
    unsigned before = g_failures;

    /* 7a: handler chains via MOVE.L old,-(SP); RTS on DIVU #0 (vec 5) */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            env.init_vectors();
            m68k_ts_main(ctx);

            /* Handler: move.l (OLD_TC_ADDR).l,-(sp) ; rts */
            {
                CodeBuf h(ctx, HANDLER_ADDR);
                h.w16(0x2F39); h.w32(OLD_TC_ADDR);
                h.w16(0x4E75);
            }

            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x206E); c.w16(0x0114);                     /* movea.l 276(a6),a0 */
            c.w16(0x23E8); c.w16(M68K_TC_TRAPCODE); c.w32(OLD_TC_ADDR);
            c.w16(0x217C); c.w32(HANDLER_ADDR); c.w16(M68K_TC_TRAPCODE);
            c.w16(0x93C9);                                    /* suba.l a1,a1 */
            c.w16(0x4EAE); c.w16(0xFEDA);                     /* jsr FindTask(NULL) */
            c.w16(0x702A);                                    /* moveq #42,d0 */
            ULONG pc_div0 = c.here();
            c.w16(0x80FC); c.w16(0x0000);                     /* divu.w #0,d0 */
            c.w16(0x4E75);

            AROSMoira cpu(ctx);
            cpu.setModel(Model::M68LC040);
            m68k_write32(ctx, 0, ctx->stack_top);
            m68k_write32(ctx, 4, ENTRY_ADDR);
            cpu.reset();
            m68k_write32(ctx, 4, EXEC_BASE);
            cpu.setSR(0x2000);
            cpu.setA(6, EXEC_BASE);
            u32 sp = cpu.getA(7) - 4;
            m68k_write32(ctx, sp, SENTINEL_ADDR);
            cpu.setA(7, sp);
            ctx->running = TRUE;
            ctx->low_guard = TRUE;

            bool hit_low_pc = false;
            ULONG last_pc = 0;
            unsigned steps = 0;
            while (ctx->running && !ctx->faulted && steps < 200)
            {
                last_pc = cpu.getPC0();
                if (last_pc < 0x100)
                    hit_low_pc = true;
                cpu.execute();
                steps++;
            }

            check(steps < 200 && !hit_low_pc,
                  "7a: RTS chain to saved default tc_TrapCode does not jump to address 0");
            check(ctx->faulted == TRUE && has_fault_log(),
                  "7a: RTS chain to saved default tc_TrapCode ends in the fault report");
            check(ctx->last_exc == 5 && ctx->last_exc_pc == pc_div0,
                  "7a: RTS chain preserves original vector 5 and faulting PC");
            check(last_pc == M68KEMU_FAULT_STUB,
                  "7a: RTS chain faults on M68KEMU_FAULT_STUB");
        }
    }

    /* 7b: JMP chain on ILLEGAL with and without room for the stub's frame. */
    for (const ULONG room : {20u, 16u})
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            env.init_vectors();
            m68k_ts_main(ctx);

            /* Handler: movea.l (OLD_TC_ADDR).l,a0 ; jmp (a0) */
            {
                CodeBuf h(ctx, HANDLER_ADDR);
                h.w16(0x2079); h.w32(OLD_TC_ADDR);
                h.w16(0x4ED0);
            }

            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x206E); c.w16(0x0114);                     /* movea.l 276(a6),a0 */
            c.w16(0x23E8); c.w16(M68K_TC_TRAPCODE); c.w32(OLD_TC_ADDR);
            c.w16(0x217C); c.w32(HANDLER_ADDR); c.w16(M68K_TC_TRAPCODE);
            ULONG pc_illegal = c.here();
            c.w16(0x4AFC);                                    /* illegal */
            c.w16(0x4E75);

            const ULONG floor = 0x8000;
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPLOWER, floor);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPUPPER, floor + 0x100);
            m68k_write32(ctx, floor - 4, CANARY_VAL);

            AROSMoira cpu(ctx);
            cpu.setModel(Model::M68LC040);
            m68k_write32(ctx, 0, ctx->stack_top);
            m68k_write32(ctx, 4, ENTRY_ADDR);
            cpu.reset();
            m68k_write32(ctx, 4, EXEC_BASE);
            cpu.setSR(0x2000);
            cpu.setA(6, EXEC_BASE);
            cpu.setA(7, floor + room);
            ctx->running = TRUE;
            ctx->low_guard = TRUE;

            bool hit_low_pc = false;
            ULONG last_pc = 0;
            unsigned steps = 0;
            while (ctx->running && !ctx->faulted && steps < 200)
            {
                last_pc = cpu.getPC0();
                if (last_pc < 0x100)
                    hit_low_pc = true;
                cpu.execute();
                steps++;
            }

            check(steps < 200 && !hit_low_pc,
                  "7b: JMP chain to saved default tc_TrapCode does not jump to address 0");
            check(ctx->faulted == TRUE && has_fault_log(),
                  "7b: JMP chain to saved default tc_TrapCode ends in the fault report");
            check(ctx->last_exc == 4 && ctx->last_exc_pc == pc_illegal,
                  "7b: JMP chain preserves original vector 4 and faulting PC");
            check(last_pc == (room == 20 ? M68KEMU_FAULT_STUB : pc_illegal),
                  "7b: JMP chain reaches the stub only when its frame fits");
            check(m68k_read32(ctx, floor - 4) == CANARY_VAL,
                  "7b: JMP chain leaves the sentinel below tc_SPLower untouched");
        }
    }

    /* 7c: child process chains its default tc_TrapCode on DIVU #0 */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            env.init_vectors();
            m68k_ts_main(ctx);
            ULONG child_shadow = trapcode_process_of(ctx, &g_child_proc.pr_Task);
            ULONG child_default_tc = child_shadow ? m68k_read32(ctx, child_shadow + M68K_TC_TRAPCODE) : 0;
            check(child_shadow && child_default_tc == M68KEMU_FAULT_STUB,
                  "7c: child starts with M68KEMU_FAULT_STUB in tc_TrapCode");

            /* Child handler: move.l (OLD_TC_ADDR).l,-(sp) ; rts */
            {
                CodeBuf h(ctx, CHILD_HANDLER);
                h.w16(0x2F39); h.w32(OLD_TC_ADDR);
                h.w16(0x4E75);
            }
            ULONG pc_child_div0 = 0;
            {
                CodeBuf c(ctx, CHILD_ENTRY);
                c.w16(0x93C9);                                /* suba.l a1,a1 */
                c.w16(0x4EAE); c.w16(0xFEDA);                 /* d0 = FindTask(NULL) */
                c.w16(0x2040);                                /* movea.l d0,a0 */
                c.w16(0x23E8); c.w16(M68K_TC_TRAPCODE); c.w32(OLD_TC_ADDR);
                c.w16(0x217C); c.w32(CHILD_HANDLER); c.w16(M68K_TC_TRAPCODE);
                c.w16(0x702A);
                pc_child_div0 = c.here();
                c.w16(0x80FC); c.w16(0x0000);                 /* divu.w #0,d0 */
                c.w16(0x4E75);
            }
            /* Only enter unbounded M68KEmu_RunTask when the default is nonzero;
               when default is 0 (old trees), chaining jumps to address 0 and
               loops through low memory without halting. */
            if (child_default_tc != 0)
            {
                ULONG regs[15] = {};
                regs[14] = EXEC_BASE;
                m68kemu_host_task = &g_child_proc.pr_Task;
                m68k_gil_obtain(ctx);
                M68KEmu_RunTask(ctx, CHILD_ENTRY, CHILD_STACK_TOP, regs);
                m68k_gil_release(ctx);
            }

            check(ctx->faulted == TRUE && has_fault_log(),
                  "7c: child chaining to default tc_TrapCode ends in the fault report");
            check(ctx->last_exc == 5 && ctx->last_exc_pc == pc_child_div0,
                  "7c: child chain preserves original vector 5 and faulting PC");
        }
    }

    /* 7d: explicitly clearing tc_TrapCode to 0 still gives the fault report */
    {
        TestEnv env;
        if (env.ctx)
        {
            m68k_write32(env.ctx, env.ctx->m68k_proc + M68K_TC_TRAPCODE, 0);
            CodeBuf c(env.ctx, ENTRY_ADDR);
            c.w16(0x702A);
            ULONG pc_div0 = c.here();
            c.w16(0x80FC); c.w16(0x0000);
            c.w16(0x4E75);
            M68KEmu_Execute(env.ctx);
            check(env.ctx->faulted == TRUE && has_fault_log(),
                  "7d: explicit tc_TrapCode == 0 still ends in the fault report");
            check(env.ctx->last_exc == 5 && env.ctx->last_exc_pc == pc_div0,
                  "7d: explicit tc_TrapCode == 0 preserves vector 5 and faulting PC");
        }
    }

    std::printf("GROUP default-trapcode-chain: %u failed\n", g_failures - before);
}

static unsigned stack_skip_count()
{
    unsigned count = 0;
    for (const auto &message : g_logs)
        if (message.find("tc_TrapCode skipped") != std::string::npos)
            ++count;
    return count;
}

static void test_default_linef_stack_boundary()
{
    const ULONG trap_codes[] = {0, M68KEMU_FAULT_STUB, HANDLER_ADDR};
    for (const ULONG trap : trap_codes)
    {
        TestEnv env;
        if (!env.ctx)
            continue;
        auto *ctx = env.ctx;
        env.init_vectors();
        m68k_ts_main(ctx);

        constexpr ULONG floor = 0x8000;
        m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPLOWER, floor);
        m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPUPPER, floor + 0x100);
        m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, trap);
        m68k_write32(ctx, floor - 4, CANARY_VAL);
        m68k_write32(ctx, floor + 10, CANARY_VAL);      /* PC slot of the Line-F frame */
        m68k_write16(ctx, ENTRY_ADDR, 0xFA00);          /* unconsumed Line-F */
        m68k_write16(ctx, ENTRY_ADDR + 2, 0x4E71);     /* nop */
        m68k_write32(ctx, 0, floor + 16);
        m68k_write32(ctx, 4, ENTRY_ADDR);

        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setSR(0x2000);
        ctx->running = TRUE;
        ctx->low_guard = TRUE;
        cpu.execute();

        if (trap == HANDLER_ADDR)
        {
            check(ctx->faulted && stack_skip_count() == 1 &&
                  m68k_read32(ctx, floor + 10) == CANARY_VAL,
                  "Line-F: installed handler needs room for the vector as well as both frames");
        }
        else
        {
            check(!ctx->faulted && cpu.getPC0() == M68KEMU_FAULT_STUB &&
                  cpu.getA(7) == floor + 8 && m68k_read32(ctx, floor + 10) == ENTRY_ADDR &&
                  m68k_read16(ctx, floor + 14) == 0x002C,
                  "Line-F: default route preserves the original frame with 16 bytes left");
            if (!ctx->faulted && cpu.getPC0() == M68KEMU_FAULT_STUB)
                cpu.execute();
            check(ctx->faulted && ctx->last_exc == 11 && ctx->last_exc_pc == ENTRY_ADDR &&
                  cpu.getA(7) == floor && has_fault_log(),
                  "Line-F: the stub reports the original fault and its frame ends at tc_SPLower");
        }
        check(m68k_read32(ctx, floor - 4) == CANARY_VAL,
              "Line-F: the sentinel below tc_SPLower stays untouched");
    }
}

/* Refuse a frame that would cross the stack floor on the initial fault
   or on a repeated fault, including after the handler has used stack. */
static void test_recursive_trap_stack_bound()
{
    unsigned before = g_failures;
    static const struct {
        ULONG size, initial_room;
        u16 handler_stack;
        bool child;
        ULONG entries;
    } cases[] = {
        {64, 64, 0, false, 4},
        {68, 68, 0, false, 5},
        {64, 64, 0, true, 4},
        {64, 6, 0, false, 0},
        {64, 64, 46, true, 1},
    };
    for (const auto &test : cases)
    {
        TestEnv env;
        if (!env.ctx)
            continue;
        struct M68KEmuContext *ctx = env.ctx;
        env.init_vectors();
        m68k_ts_main(ctx);

        const ULONG sp_lower = 0x8000;
        const ULONG sp_top = sp_lower + test.size;
        static const ULONG sentinel[4] = { 0xDEADBEEFu, 0xCAFEBABEu, 0x11223344u, 0x55667788u };
        for (unsigned k = 0; k < 4; ++k)
            m68k_write32(ctx, sp_lower - 16 + k * 4, sentinel[k]);
        m68k_write32(ctx, REC_COUNT_ADDR, 0);
        ULONG shadow = ctx->m68k_proc;
        if (test.child)
        {
            m68kemu_host_task = &g_child_proc.pr_Task;
            shadow = trapcode_process_of(ctx, m68kemu_host_task);
            check(shadow && shadow != ctx->m68k_proc, "8: child has its own shadow");
            if (!shadow || shadow == ctx->m68k_proc)
                continue;
            m68k_set_child_stack(ctx, shadow, m68kemu_host_task, sp_lower, sp_top);
            check(m68k_read32(ctx, shadow + M68K_TC_SPLOWER) == sp_lower &&
                  m68k_read32(ctx, shadow + M68K_TC_SPUPPER) == sp_top,
                  "8: child has its own stack bounds");
        }
        else
        {
            m68k_write32(ctx, shadow + M68K_TC_SPLOWER, sp_lower);
            m68k_write32(ctx, shadow + M68K_TC_SPUPPER, sp_top);
        }
        m68k_write32(ctx, shadow + M68K_TC_TRAPCODE, HANDLER_ADDR);

        /* Count entries, optionally reserve locals, then fault. */
        {
            CodeBuf h(ctx, HANDLER_ADDR);
            h.w16(0x52B9); h.w32(REC_COUNT_ADDR);
            if (test.handler_stack)
            {
                h.w16(0x4FEF);  /* lea -n(sp),sp */
                h.w16(static_cast<u16>(-test.handler_stack));
            }
            h.w16(0x4AFC);
        }
        /* The program sets A7 = the selected SP and executes ILLEGAL. */
        {
            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x2E7C); c.w32(sp_lower + test.initial_room);   /* movea.l #initial_sp,a7 */
            c.w16(0x4AFC);                  /* illegal */
            c.w16(0x4E75);                  /* rts */
        }

        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        m68k_write32(ctx, 0, ctx->stack_top);
        m68k_write32(ctx, 4, ENTRY_ADDR);
        cpu.reset();
        m68k_write32(ctx, 4, EXEC_BASE);
        cpu.setSR(0x2000);
        cpu.setA(6, EXEC_BASE);
        u32 sp = cpu.getA(7) - 4;
        m68k_write32(ctx, sp, SENTINEL_ADDR);
        cpu.setA(7, sp);
        ctx->running = TRUE;
        ctx->low_guard = TRUE;

        unsigned steps = 0;
        while (ctx->running && !ctx->faulted && steps < 400)
        {
            cpu.execute();
            steps++;
        }

        bool sentinel_ok = true;
        for (unsigned k = 0; k < 4; ++k)
            if (m68k_read32(ctx, sp_lower - 16 + k * 4) != sentinel[k])
                sentinel_ok = false;

        check(steps < 400 && ctx->faulted == TRUE && has_fault_log(),
              "8: unsafe stack ends at the fault report");
        check(stack_skip_count() == 1, "8: stack-bound skip logs one diagnostic line");
        check(m68k_read32(ctx, REC_COUNT_ADDR) == test.entries,
              "8: handler enters only while both frames and the vector fit");
        check(sentinel_ok, "8: all 16 sentinel bytes below tc_SPLower stayed untouched");
    }

    /* 8b (E2): A7 moved onto a private stack outside [tc_SPLower, tc_SPUpper]
       without StackSwap or updating the bounds still enters tc_TrapCode. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            const ULONG decl_lower = 0x8000;
            const ULONG decl_upper = 0x8400;
            const ULONG custom_sp = 0x7800; /* below decl_lower, valid RAM */

            m68k_write32(ctx, REC_COUNT_ADDR, 0);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPLOWER, decl_lower);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPUPPER, decl_upper);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
            emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);

            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x224F);                  /* movea.l a7,a1 (save entry SP) */
            c.w16(0x2E7C); c.w32(custom_sp);/* movea.l #custom_sp,a7 */
            c.w16(0x4E43);                  /* trap #3 (vec 35) */
            c.w16(0x2E49);                  /* movea.l a1,a7 (restore entry SP) */
            c.w16(0x7055);                  /* moveq #$55,d0 */
            c.w16(0x4E75);                  /* rts */

            LONG rc = M68KEmu_Execute(ctx);
            TrapRecord r0 = read_record(ctx, REC_BUF_ADDR, 0);
            check(!ctx->faulted && stack_skip_count() == 0 && rc == 0x55,
                  "8b: handler entered and resumed when A7 is outside [tc_SPLower, tc_SPUpper]");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == 1 && r0.vector == 35,
                  "8b: custom-stack exception recorded vector 35");
        }
    }

    std::printf("GROUP recursive-stack-bound: %u failed\n", g_failures - before);
}

static void test_trap_device_addresses()
{
    static const struct { ULONG ssp, handler; } cases[] = {
        {M68KEMU_CUSTOM_END + 8, HANDLER_ADDR},   /* Vector only overlaps the device. */
        {M68KEMU_CUSTOM_END + 4, HANDLER_ADDR},   /* Frame overlaps the device too. */
        {0x8400, M68KEMU_CUSTOM_BASE},
        {0x8400, M68KEMU_CUSTOM_BASE - 2},         /* The second prefetch word. */
        {0x8400, M68KEMU_CIA_BASE},
    };
    for (const auto &test : cases)
    {
        TestEnv env;
        if (!env.ctx)
            continue;
        auto *ctx = env.ctx;
        env.init_vectors();
        m68k_ts_main(ctx);
        m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, test.handler);
        m68k_write16(ctx, ENTRY_ADDR, 0x4AFC);     /* illegal */
        m68k_write32(ctx, 0, test.ssp);
        m68k_write32(ctx, 4, ENTRY_ADDR);

        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setSR(0x2000);
        ctx->running = TRUE;
        ctx->low_guard = TRUE;
        cpu.execute();

        check(ctx->faulted && has_fault_log() && cpu.getPC0() == M68KEMU_FAULT_STUB,
              "device address in the trap entry goes to the fault report");
    }
}

static void test_reserved_root_shadow()
{
    TestEnv env;
    if (!env.ctx)
        return;
    auto *ctx = env.ctx;
    ULONG root = ctx->m68k_proc;

    /* The spawned root owns its reserved slot before its first refresh. */
    ctx->emu_task = &g_child_proc.pr_Task;
    check(root && trapcode_shadow_lookup(ctx, root) == &g_parent_proc.pr_Task,
          "root handoff starts with the launcher recorded in the registry");
    check(m68k_task_shadow(ctx, &g_child_proc.pr_Task) == root &&
          m68k_task_shadow(ctx, &g_parent_proc.pr_Task) == 0,
          "lookup reserves the root slot during handoff");
    ULONG launcher = trapcode_process_of(ctx, &g_parent_proc.pr_Task);
    check(launcher && launcher != root &&
          m68k_task_shadow(ctx, &g_parent_proc.pr_Task) == launcher,
          "refresh and read-only lookup use the same launcher shadow");
}

/* Mock 68040 FPU engine: report a configured exception, or complete
   one configured Line-F instruction when asked to step it. */
struct MockFpuDomain
{
    ULONG trigger_pc = 0;
    ULONG trigger_addr = 0;
    ULONG trigger_vec = 0;
    ULONG trigger_op = 0;
    bool fired = false;
    ULONG step_pc = 0;
    ULONG trigger_format = 0;
    ULONG trigger_ea = 0;
};

struct MockFpuCPU
{
    MockFpuDomain *dom;
    ULONG regs[M68KENG_REG_COUNT];
};

static LONG mock_domain_destroy(struct M68KEngDomain *) { return M68KENG_OK; }
static LONG mock_invalidate(struct M68KEngDomain *, ULONG, ULONG) { return M68KENG_OK; }
static LONG mock_get_stats(struct M68KEngDomain *, struct M68KEngStats *) { return M68KENG_OK; }
static LONG mock_fpu_get_state(struct M68KEngCPU *, struct M68KEngFPUState *s)
{
    std::memset(s, 0, sizeof(*s));
    s->size_of = sizeof(*s);
    return M68KENG_OK;
}
static LONG mock_fpu_set_state(struct M68KEngCPU *, const struct M68KEngFPUState *) { return M68KENG_OK; }
static LONG mock_fpu_step(struct M68KEngCPU *c, struct M68KEngFPUStep *step)
{
    const auto *dom = reinterpret_cast<MockFpuCPU *>(c)->dom;
    if (!dom->step_pc || step->pc != dom->step_pc)
        return M68KENG_ERR_UNSUPPORTED;
    step->next_pc = step->pc + 4;
    return M68KENG_OK;
}

static LONG mock_cpu_create(struct M68KEngDomain *d, APTR, struct M68KEngCPU **out)
{
    auto *c = new MockFpuCPU{};
    c->dom = reinterpret_cast<MockFpuDomain *>(d);
    *out = reinterpret_cast<struct M68KEngCPU *>(c);
    return M68KENG_OK;
}

static LONG mock_cpu_destroy(struct M68KEngCPU *c)
{
    delete reinterpret_cast<MockFpuCPU *>(c);
    return M68KENG_OK;
}

static LONG mock_get_reg(struct M68KEngCPU *c, ULONG reg, ULONG *val)
{
    if (reg >= M68KENG_REG_COUNT)
        return M68KENG_ERR_ARG;
    *val = reinterpret_cast<MockFpuCPU *>(c)->regs[reg];
    return M68KENG_OK;
}

static LONG mock_set_reg(struct M68KEngCPU *c, ULONG reg, ULONG val)
{
    if (reg >= M68KENG_REG_COUNT)
        return M68KENG_ERR_ARG;
    reinterpret_cast<MockFpuCPU *>(c)->regs[reg] = val;
    return M68KENG_OK;
}

static LONG mock_run(struct M68KEngCPU *c, ULONG, struct M68KEngExit *ex)
{
    auto *mc = reinterpret_cast<MockFpuCPU *>(c);
    ULONG pc = mc->regs[M68KENG_REG_PC];
    if (!mc->dom->fired && pc == mc->dom->trigger_pc)
    {
        mc->dom->fired = true;
        ex->reason = M68KENG_STOP_EXCEPTION;
        ex->pc = pc;
        ex->address = mc->dom->trigger_addr;
        ex->vector = mc->dom->trigger_vec;
        ex->opcode = mc->dom->trigger_op;
        ex->format = mc->dom->trigger_format;
        ex->ea = mc->dom->trigger_ea;
        ex->retired = (ex->format == 3) ? 1 : 0;
        return M68KENG_OK;
    }
    ex->reason = M68KENG_STOP_UNSUPPORTED;
    ex->pc = pc;
    ex->retired = 0;
    return M68KENG_OK;
}

static const struct M68KEngOps g_mock_fpu_ops = {
    sizeof(struct M68KEngOps),
    M68KENG_ABI_MAJOR,
    M68KENG_ABI_MINOR_FPU,
    M68KENG_CAP_BASE | M68KENG_CAP_FPU,
    64,
    "mock-fpu-040",
    nullptr,
    mock_domain_destroy,
    mock_invalidate,
    mock_cpu_create,
    mock_cpu_destroy,
    mock_get_reg,
    mock_set_reg,
    mock_run,
    mock_get_stats,
    M68KENG_FPU_PROFILE_68040,
    mock_fpu_get_state,
    mock_fpu_set_state,
    mock_fpu_step,
};

/* Group 9: Format Error (vector 14, D2) and JIT engine-active FPU exceptions
   entering tc_TrapCode through engEnterHandler() (FTRAPcc vector 7, R2;
   BSUN vector 48 with zero vector slot, R2 + D2). */
static void test_format_error_and_engine_fpu()
{
    unsigned before = g_failures;

    /* 9a: Format Error (vector 14) from RTE with bogus format word 0xF000. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            m68k_write32(ctx, REC_COUNT_ADDR, 0);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
            emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);

            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x3F3C); c.w16(0xF000);         /* move.w #$F000,-(sp) (bad format) */
            c.w16(0x2F3C); c.w32(ENTRY_ADDR);     /* move.l #ENTRY_ADDR,-(sp) */
            c.w16(0x3F3C); c.w16(0x2000);         /* move.w #$2000,-(sp) */
            c.w16(0x4E73);                        /* rte -> vector 14 Format Error */
            ULONG pc_after_rte = c.here();
            c.w16(0x4FEF); c.w16(0x0008);         /* lea 8(sp),sp (drop bogus frame) */
            c.w16(0x7014);                        /* moveq #$14,d0 */
            c.w16(0x4E75);                        /* rts */

            LONG rc = M68KEmu_Execute(ctx);
            TrapRecord r0 = read_record(ctx, REC_BUF_ADDR, 0);
            check(!ctx->faulted && rc == 0x14, "9a: Format Error (vec 14) dispatched and resumed");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == 1 &&
                  r0.vector == 14 && r0.format_word == 0x0038 && r0.stacked_pc == pc_after_rte,
                  "9a: Format Error recorded vector 14, format word 0x0038 and post-RTE PC");
        }
    }

    /* 9b: JIT engine active -- taken FTRAPcc (vector 7) through engEnterHandler(). */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            m68k_write32(ctx, REC_COUNT_ADDR, 0);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
            emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);

            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x4E71);                        /* nop: clear reset flags so engSlice enters */
            ULONG pc_ftrap = c.here();
            c.w16(0xF27C);                        /* ftrapcc (no operand) */
            ULONG pc_after = c.here();
            c.w16(0x7033);                        /* moveq #$33,d0 */
            c.w16(0x4E75);                        /* rts */

            MockFpuDomain dom = { pc_ftrap, pc_after, 7, 0xF27C, false };
            ctx->eng_ops = &g_mock_fpu_ops;
            ctx->eng_domain = reinterpret_cast<struct M68KEngDomain *>(&dom);
            ctx->eng_host.fpu_profile = M68KENG_FPU_PROFILE_68040;
            ctx->eng_mode = M68KCPU_AUTO;
            ctx->eng_run = TRUE;

            LONG rc = M68KEmu_Execute(ctx);
            ctx->eng_run = FALSE;
            ctx->eng_mode = 0;
            ctx->eng_domain = nullptr;
            ctx->eng_ops = nullptr;

            TrapRecord r0 = read_record(ctx, REC_BUF_ADDR, 0);
            check(dom.fired && !ctx->faulted && rc == 0x33,
                  "9b: engine-active FTRAPcc (vec 7) entered tc_TrapCode and resumed");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == 1 &&
                  r0.vector == 7 && r0.format_word == 0x201C &&
                  r0.stacked_pc == pc_after && r0.fmt2_ia == pc_ftrap,
                  "9b: engine-active FTRAPcc recorded vec 7, format 0x201C, next PC and IA");
        }
    }

    /* 9c: JIT engine active -- BSUN (vector 48) with an initially zero slot. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            m68k_write32(ctx, REC_COUNT_ADDR, 0);
            m68k_write32(ctx, 48 * 4, 0);
            m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
            emit_trap_handler(ctx, HANDLER_ADDR, REC_COUNT_ADDR, REC_BUF_ADDR, 0, 0);

            CodeBuf c(ctx, ENTRY_ADDR);
            c.w16(0x4E71);                        /* nop: clear reset flags so engSlice enters */
            ULONG pc_bsun = c.here();
            c.w16(0xF280); c.w16(0x0000);         /* fbcc.w (4 bytes) */
            c.w16(0x7044);                        /* moveq #$44,d0 */
            c.w16(0x4E75);                        /* rts */

            MockFpuDomain dom = { pc_bsun, pc_bsun, 48, 0xF280, false };
            ctx->eng_ops = &g_mock_fpu_ops;
            ctx->eng_domain = reinterpret_cast<struct M68KEngDomain *>(&dom);
            ctx->eng_host.fpu_profile = M68KENG_FPU_PROFILE_68040;
            ctx->eng_mode = M68KCPU_AUTO;
            ctx->eng_run = TRUE;

            LONG rc = M68KEmu_Execute(ctx);
            ctx->eng_run = FALSE;
            ctx->eng_mode = 0;
            ctx->eng_domain = nullptr;
            ctx->eng_ops = nullptr;

            TrapRecord r0 = read_record(ctx, REC_BUF_ADDR, 0);
            check(dom.fired && !ctx->faulted && rc == 0x44,
                  "9c: engine-active BSUN (vec 48, initially zero slot) entered tc_TrapCode and resumed");
            check(m68k_read32(ctx, REC_COUNT_ADDR) == 1 &&
                  r0.vector == 48 && r0.format_word == 0x00C0 && r0.stacked_pc == pc_bsun,
                  "9c: engine-active BSUN recorded vec 48, format 0x00C0 and faulting PC");
        }
    }

    /* 9d: a completed Line-F step resumes even when vector 11 is guarded. */
    {
        TestEnv env;
        if (env.ctx)
        {
            struct M68KEmuContext *ctx = env.ctx;
            MockFpuDomain dom;
            {
                constexpr ULONG vbr = 0x200;
                m68k_write32(ctx, vbr + 11 * 4, M68KEMU_FAULT_STUB);
                CodeBuf c(ctx, ENTRY_ADDR);
                c.w16(0x203C); c.w32(vbr);        /* move.l #$200,d0 */
                c.w16(0x4E7B); c.w16(0x0801);    /* movec d0,vbr */
                dom.step_pc = c.here();
                c.w16(0xF200); c.w16(0x0000);    /* four-byte FPU instruction */
                c.w16(0x7055);                   /* moveq #$55,d0 */
                c.w16(0x4E75);                   /* rts */
            }
            ctx->eng_ops = &g_mock_fpu_ops;
            ctx->eng_domain = reinterpret_cast<struct M68KEngDomain *>(&dom);
            ctx->eng_host.fpu_profile = M68KENG_FPU_PROFILE_68040;
            ctx->eng_mode = M68KCPU_AUTO;
            ctx->eng_run = TRUE;

            LONG rc = M68KEmu_Execute(ctx);
            ctx->eng_run = FALSE;
            ctx->eng_mode = 0;
            ctx->eng_domain = nullptr;
            ctx->eng_ops = nullptr;

            check(!ctx->faulted && rc == 0x55,
                  "9d: instruction after a completed FPU step runs with guarded vector 11");
        }
    }

    std::printf("GROUP format-error-and-engine-fpu: %u failed\n", g_failures - before);
}

static void check_fpu_trap_return(AROSMoira &cpu, const MockFpuDomain &dom, ULONG sp)
{
    auto *ctx = cpu.ctx;
    const ULONG frame = cpu.getA(7) + 4;
    const bool format3 = dom.trigger_format == 3;
    const bool entered = dom.fired && ctx->running && cpu.getPC0() == HANDLER_ADDR;
    check(entered && frame == sp - ((format3) ? 12 : 8) &&
          m68k_read32(ctx, frame - 4) == dom.trigger_vec &&
          m68k_read16(ctx, frame) == 0x2004 &&
          m68k_read32(ctx, frame + 2) == dom.trigger_addr &&
          m68k_read16(ctx, frame + 6) == ((dom.trigger_format << 12) | (dom.trigger_vec * 4)) &&
          (!format3 || m68k_read32(ctx, frame + 8) == dom.trigger_ea),
          "arithmetic FPU trap: handler entry has the vector and the delivered CPU frame");

    if (entered)
    {
        cpu.engFallback();  /* addq.l #4,sp */
        cpu.engFallback();  /* rte */
    }
    check(entered && ctx->running && !ctx->faulted && cpu.getPC0() == dom.trigger_addr &&
          cpu.getSR() == 0x2004 && cpu.getA(7) == sp &&
          ctx->last_exc == dom.trigger_vec && m68k_read32(ctx, 14 * 4) == M68KEMU_FAULT_STUB,
          "arithmetic FPU trap: RTE restores PC, SR, SP and leaves vector 14 intact");
}

enum class FpuTrapCase { RETURN, DEFAULT_STUB, SHORT_STACK };

static void prepare_fpu_trap_program(TestEnv &env, const MockFpuDomain &dom, FpuTrapCase scenario)
{
    auto *ctx = env.ctx;
    env.init_vectors();
    const bool format3 = dom.trigger_format == 3;
    const ULONG frame_size = (format3) ? 12 : 8;
    const ULONG shortage = (scenario == FpuTrapCase::SHORT_STACK) ? 1 : 0;
    const ULONG lower = USER_STACK_TOP - frame_size - 12 + shortage;
    m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPLOWER, lower);
    m68k_write32(ctx, ctx->m68k_proc + M68K_TC_SPUPPER, USER_STACK_TOP);
    if (scenario != FpuTrapCase::DEFAULT_STUB)
        m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR);
    m68k_write16(ctx, HANDLER_ADDR, 0x588F);       /* addq.l #4,sp */
    m68k_write16(ctx, HANDLER_ADDR + 2, 0x4E73);  /* rte */
    m68k_write16(ctx, ENTRY_ADDR, 0x4E71);        /* nop */
    m68k_write16(ctx, dom.trigger_pc, static_cast<u16>(dom.trigger_op));
    m68k_write16(ctx, dom.trigger_pc + 2, (format3) ? 0x6400 : 0x0000); /* FMOVE.S or FNOP */
    m68k_write16(ctx, dom.trigger_pc + 4, 0x4E71);
    m68k_write32(ctx, 0, USER_STACK_TOP);
    m68k_write32(ctx, 4, ENTRY_ADDR);
}

static void test_fpu_arithmetic_trap(ULONG vector, ULONG format, FpuTrapCase scenario)
{
    const bool format3 = format == 3;
    constexpr ULONG fp_pc = ENTRY_ADDR + 2;
    MockFpuDomain dom;
    dom.trigger_pc = fp_pc;
    dom.trigger_addr = (format3) ? fp_pc + 4 : fp_pc;
    dom.trigger_vec = vector;
    dom.trigger_op = (format3) ? 0xF210 : 0xF280;
    dom.trigger_format = format;
    dom.trigger_ea = (format3) ? REC_BUF_ADDR : 0;
    auto ops = g_mock_fpu_ops;
    ops.abi_minor = M68KENG_ABI_MINOR_FPU_EXC;
    ops.caps |= M68KENG_CAP_FPU_EXC;

    TestEnv env;
    auto *ctx = env.ctx;
    if (!ctx)
        return;
    prepare_fpu_trap_program(env, dom, scenario);
    m68k_ts_main(ctx);
    ctx->eng_ops = &ops;
    ctx->eng_domain = reinterpret_cast<struct M68KEngDomain *>(&dom);
    ctx->eng_caps = ops.caps;
    ctx->eng_host.fpu_profile = M68KENG_FPU_PROFILE_68040;
    ctx->eng_mode = M68KCPU_AUTO;
    ctx->eng_run = TRUE;
    ctx->running = TRUE;

    constexpr ULONG sp = USER_STACK_TOP;
    UBYTE before[24];
    std::memset(before, 0xA5, sizeof(before));
    std::memcpy(ctx->mem + sp - sizeof(before), before, sizeof(before));
    m68k_gil_obtain(ctx);
    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setSR(0x2004);
    ctx->low_guard = TRUE;
    cpu.engFallback();  /* nop: clear the pending IRQ check after setSR() */
    ULONG retired = 0;
    const bool delivered = cpu.engSlice(false, retired) && dom.fired;

    if (scenario == FpuTrapCase::RETURN)
        check_fpu_trap_return(cpu, dom, sp);
    else if (scenario == FpuTrapCase::DEFAULT_STUB)
        check(delivered && ctx->faulted && has_fault_log() && stack_skip_count() == 0 &&
              ctx->last_exc == vector && ctx->last_exc_pc == fp_pc &&
              cpu.getPC0() == M68KEMU_FAULT_STUB && cpu.getA(7) == sp - 8,
              "arithmetic FPU trap: the default stub reports immediately without a vector push");
    else
        check(delivered && ctx->faulted && has_fault_log() && stack_skip_count() == 1 &&
              ctx->last_exc == vector && ctx->last_exc_pc == fp_pc && cpu.getA(7) == sp &&
              !std::memcmp(ctx->mem + sp - sizeof(before), before, sizeof(before)),
              "format 3 trap: one byte short is rejected before any frame write");
}

static void test_removed_during_trap_entry()
{
    struct TrapCPU : AROSMoira
    {
        using AROSMoira::AROSMoira;

        void didJumpToVector(int vector, u32 addr) override
        {
            if (vector == 4)
                ts->running = FALSE;
            AROSMoira::didJumpToVector(vector, addr);
        }
    };

    TestEnv env;
    auto *ctx = env.ctx;
    if (!ctx)
        return;
    env.init_vectors();
    m68k_ts_main(ctx);
    m68k_write32(ctx, ctx->m68k_proc + M68K_TC_TRAPCODE, HANDLER_ADDR | 1);
    ctx->running = TRUE;
    m68k_write32(ctx, 0, USER_STACK_TOP);
    m68k_write32(ctx, 4, ENTRY_ADDR);
    m68k_write16(ctx, ENTRY_ADDR, 0x4AFC);   /* ILLEGAL */
    m68k_gil_obtain(ctx);
    TrapCPU cpu(ctx);
    cpu.ts->exec_task = TRUE;
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setSR(0x2000);
    cpu.engFallback();
    check(cpu.taskRemoved() && ctx->running && !ctx->faulted && cpu.getA(7) == USER_STACK_TOP - 8 &&
          cpu.runGuestInstructions(false) == 0,
          "a removed runner finishes exception entry without reporting an invalid trap handler");
    m68k_gil_release(ctx);
}

} // namespace

int main()
{
    test_shadow_preservation();
    test_six_exceptions_and_recovery();
    test_special_cases_and_linef();
    test_no_handler_restore_and_invalid();
    test_child_call68k_and_input_cpu();
    test_default_trapcode_chaining();
    test_default_linef_stack_boundary();
    test_recursive_trap_stack_bound();
    test_trap_device_addresses();
    test_reserved_root_shadow();
    test_format_error_and_engine_fpu();
    test_fpu_arithmetic_trap(52, 3, FpuTrapCase::RETURN);
    test_fpu_arithmetic_trap(49, 0, FpuTrapCase::RETURN);
    test_fpu_arithmetic_trap(54, 0, FpuTrapCase::DEFAULT_STUB);
    test_fpu_arithmetic_trap(52, 3, FpuTrapCase::SHORT_STACK);
    test_removed_during_trap_entry();
    std::printf("TOTAL: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
