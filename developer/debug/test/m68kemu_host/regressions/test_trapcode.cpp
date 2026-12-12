/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Verify that tc_TrapCode and ExecBase->TaskTrapCode start at the fault stub
    and tc_TrapData starts at 0. Task trap fields survive FindTask refreshes
    and stay local to the task's 68k shadow.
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
static constexpr ULONG CHILD_HANDLER = 0x3C00;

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
};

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

    /* Guest writes tc_TrapCode and tc_TrapData; FindTask() refresh must preserve both. */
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

} // namespace

int main()
{
    test_shadow_preservation();
    std::printf("TOTAL: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
