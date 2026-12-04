/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
/* Use the child projection fixture's native process and scheduler stand-ins. */
#define main child_projection_main
#include "test_child_projection.c"
#undef main

#define MIN_CHILD_STACK 16384u
#define ALIGNED_CHILD_STACK 32784u
#define STACKSWAP_STRUCT 0x2100u
#define SWAP_LOWER 0x22000u
#define SWAP_UPPER 0x24000u
#define CUSTOM_LOWER 0x25000u
#define CUSTOM_UPPER 0x26000u

static ULONG lookup(struct M68KEmuContext *ctx, struct Task *task)
{
    struct FixtureCpu cpu = { { 0 } };

    named_task = task;
    cpu.a[1] = task ? NAME : 0;
    return (ULONG)thunk_exec_FindTask(ctx, &cpu);
}

static int task_stack(struct M68KEmuContext *ctx, ULONG p, ULONG l, ULONG u, ULONG sp)
{
    return p && m68k_read32(ctx, p + 58) == l &&
           m68k_read32(ctx, p + 62) == u && m68k_read32(ctx, p + 54) == sp;
}

static int dos_stack(struct M68KEmuContext *ctx, ULONG p, ULONG size, ULONG upper)
{
    return p && m68k_read32(ctx, p + 132) == size &&
           m68k_read32(ctx, p + 144) == (upper >> 2);
}

static void check_root_and_native(struct M68KEmuContext *ctx)
{
    struct FixtureCpu cpu = { { 0 } };
    struct Process *launcher = &root, *main_process = &pool[0];
    ULONG native;

    reset(ctx);
    check(dos_stack(ctx, ROOT, 0x18008, MEMORY), "root Process publishes its reserved bytes and top BPTR");
    check(task_stack(ctx, ROOT, MEMORY - 0x18008, MEMORY, MEMORY - 4),
          "root Process starts with its reserved bounds and initial A7");

    /* A synchronous launch initially projected the launcher as ThisTask.
       The real 68k task has started, but has yet to call FindTask itself. */
    main_process->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    current = &main_process->pr_Task;
    lock_owner = current;
    ctx->emu_task = current;
    child_states[0].run_cpu = &cpu;
    cpu.a[7] = MEMORY - 68;
    launcher->pr_Task.native_sp[0] = 0xf0000080u;
    launcher->pr_Task.native_sp[1] = 0xf0000000u;
    launcher->pr_Task.native_sp[2] = 0xf0000100u;
    native = lookup(ctx, &launcher->pr_Task);
    check(native && native != ROOT && task_stack(ctx, native, 0, 0, 0) &&
          dos_stack(ctx, native, 0, 0), "the native launcher has its own shadow with zero stack fields");
    check(lookup(ctx, NULL) == ROOT && task_stack(ctx, ROOT, MEMORY - 0x18008, MEMORY, cpu.a[7]) &&
          dos_stack(ctx, ROOT, 0x18008, MEMORY), "the launched root owns the original shadow and publishes its live A7");

    /* R2: FindCliProc() copies native pr_StackSize into a "Process" shadow;
       m68k_task_stack() for a native CLI process keeps pr_StackSize and clears
       only guest-address fields (pr_StackBase and tc_SP*). */
    {
        ULONG cli_shadow = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_PROCESS, MEMF_CLEAR);
        const ULONG native_cli_stack = 24576u;

        m68k_write32(ctx, cli_shadow + 132, native_cli_stack);
        m68k_write32(ctx, cli_shadow + 144, 0x12345678u);
        m68k_write32(ctx, cli_shadow + 54, 0x11111111u);
        m68k_write32(ctx, cli_shadow + 58, 0x22222222u);
        m68k_write32(ctx, cli_shadow + 62, 0x33333333u);
        m68k_task_stack(ctx, cli_shadow, &launcher->pr_Task);
        check(m68k_read32(ctx, cli_shadow + 132) == native_cli_stack &&
              m68k_read32(ctx, cli_shadow + 144) == 0 &&
              task_stack(ctx, cli_shadow, 0, 0, 0),
              "R2: native CLI process preserves layout pr_StackSize and clears guest stack pointers");
        M68KEmu_HeapFree(ctx, cli_shadow, M68K_SIZEOF_PROCESS);
    }

    /* R1: a native task running 68k code (e.g. a BOOPSI dispatcher or hook,
       neither root nor a 68k child, with a real M68KTaskState) keeps its
       swapped bounds across StackSwap() and receives them back on swap-back. */
    {
        struct FixtureCpu ncpu = { { 0 } };
        struct Process *native_cb = &pool[2];
        ULONG orig_sp = 0x20800u, swap_sp = SWAP_UPPER - 32;
        ULONG native_shadow;

        memset(native_cb, 0, sizeof(*native_cb));
        native_cb->pr_Task.tc_Node.ln_Type = NT_PROCESS;
        memset(&child_states[2], 0, sizeof(child_states[2]));
        current = lock_owner = &native_cb->pr_Task;
        child_states[2].cur_cpu = &ncpu;
        ncpu.a[7] = orig_sp;
        ncpu.a[0] = STACKSWAP_STRUCT;
        raw32(ctx, STACKSWAP_STRUCT, SWAP_LOWER);
        raw32(ctx, STACKSWAP_STRUCT + 4, SWAP_UPPER);
        raw32(ctx, STACKSWAP_STRUCT + 8, swap_sp);
        (void)thunk_exec_StackSwap(ctx, &ncpu);
        native_shadow = guest_of(ctx, &native_cb->pr_Task);
        check(native_shadow && ncpu.a[7] == swap_sp &&
              task_stack(ctx, native_shadow, SWAP_LOWER, SWAP_UPPER, swap_sp) &&
              m68k_read32(ctx, STACKSWAP_STRUCT) == 0 &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 4) == 0 &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 8) == orig_sp,
              "R1: native task StackSwap projects swapped bounds and saves 0/0");
        /* Refresh via FindTask(NULL) while on the swapped stack keeps L/U. */
        check(lookup(ctx, NULL) == native_shadow &&
              task_stack(ctx, native_shadow, SWAP_LOWER, SWAP_UPPER, swap_sp),
              "R1: native task FindTask(NULL) keeps swapped bounds");
        /* Second StackSwap returns SWAP_LOWER/SWAP_UPPER in the struct. */
        ncpu.a[7] = swap_sp - 16;
        (void)thunk_exec_StackSwap(ctx, &ncpu);
        check(ncpu.a[7] == orig_sp &&
              m68k_read32(ctx, STACKSWAP_STRUCT) == SWAP_LOWER &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 4) == SWAP_UPPER &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 8) == swap_sp - 16 &&
              task_stack(ctx, native_shadow, 0, 0, orig_sp),
              "R1: native task swap-back returns original swapped bounds in StackSwapStruct");
        child_states[2].cur_cpu = NULL;
        current = lock_owner = &main_process->pr_Task;
    }
}

static void check_child_entry(struct M68KEmuContext *ctx, ULONG entry, ULONG top)
{
    struct FixtureCpu cpu = { { 0 } };
    struct M68KTaskState *state = m68k_ts(ctx);
    struct Task *child = current;
    ULONG child_addr = guest_of(ctx, child);
    ULONG size = child == &pool[0].pr_Task ? MIN_CHILD_STACK : ALIGNED_CHILD_STACK;
    ULONG bottom = top - size, old_sp = top - 20;

    cpu.a[7] = old_sp;
    state->run_cpu = &cpu;
    check(lookup(ctx, NULL) == child_addr && task_stack(ctx, child_addr, bottom, top, old_sp) &&
          dos_stack(ctx, child_addr, size, top), "FindTask(NULL) in child code reports the stack used for that entry");
    if (entry == ENTRY)
    {
        ULONG new_sp = SWAP_UPPER - 36;

        cpu.a[0] = STACKSWAP_STRUCT;
        raw32(ctx, STACKSWAP_STRUCT, SWAP_LOWER);
        raw32(ctx, STACKSWAP_STRUCT + 4, SWAP_UPPER);
        raw32(ctx, STACKSWAP_STRUCT + 8, new_sp);
        (void)thunk_exec_StackSwap(ctx, &cpu);
        check(cpu.a[7] == new_sp && task_stack(ctx, child_addr, SWAP_LOWER, SWAP_UPPER, new_sp),
              "StackSwap immediately projects the new child Task bounds and A7");
        check(m68k_read32(ctx, STACKSWAP_STRUCT) == bottom &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 4) == top &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 8) == old_sp,
              "StackSwap saves the child's original bounds and A7");
        check(dos_stack(ctx, child_addr, size, top),
              "the child DOS fields continue to describe its allocation");

        /* Model the parent inspecting a child suspended on the new stack. */
        parent_runs();
        cpu.a[7] = new_sp - 12;
        check(lookup(ctx, child) == child_addr &&
              task_stack(ctx, child_addr, SWAP_LOWER, SWAP_UPPER, cpu.a[7]),
              "named lookup reports the suspended child's active stack and saved A7");
        /* D2: while the JIT engine owns this task's live registers mid-slice
           (eng_active && eng_caller == child), do not publish a stale A7. */
        ctx->eng_active = TRUE;
        ctx->eng_caller = child;
        check(lookup(ctx, child) == child_addr &&
              task_stack(ctx, child_addr, SWAP_LOWER, SWAP_UPPER, 0) &&
              dos_stack(ctx, child_addr, size, top),
              "D2: mid-slice engine-owned task publishes tc_SPReg 0 instead of stale A7");
        ctx->eng_active = FALSE;
        ctx->eng_caller = NULL;
        check(lookup(ctx, child) == child_addr &&
              task_stack(ctx, child_addr, SWAP_LOWER, SWAP_UPPER, cpu.a[7]),
              "D2: after engine slice returns, named lookup publishes current A7");
        check(task_stack(ctx, ROOT, ctx->stack_bottom, ctx->stack_top, ctx->stack_top - 4),
              "the parent's stack fields survive the child's swap");
        current = lock_owner = child;

        (void)thunk_exec_StackSwap(ctx, &cpu);
        check(cpu.a[7] == old_sp && lookup(ctx, NULL) == child_addr &&
              task_stack(ctx, child_addr, bottom, top, old_sp) &&
              dos_stack(ctx, child_addr, size, top),
              "swapping back restores the child's active bounds and A7");

        /* D1: child writes custom bounds directly into tc_SPLower/tc_SPUpper
           (manual stack switch). FindTask(NULL) and StackSwap must preserve
           and exchange them, matching root behavior. */
        m68k_write32(ctx, child_addr + 58, CUSTOM_LOWER);
        m68k_write32(ctx, child_addr + 62, CUSTOM_UPPER);
        check(lookup(ctx, NULL) == child_addr &&
              task_stack(ctx, child_addr, CUSTOM_LOWER, CUSTOM_UPPER, old_sp),
              "D1: child preserves guest-written tc_SPLower/tc_SPUpper across FindTask(NULL)");
        raw32(ctx, STACKSWAP_STRUCT, SWAP_LOWER);
        raw32(ctx, STACKSWAP_STRUCT + 4, SWAP_UPPER);
        raw32(ctx, STACKSWAP_STRUCT + 8, new_sp);
        (void)thunk_exec_StackSwap(ctx, &cpu);
        check(m68k_read32(ctx, STACKSWAP_STRUCT) == CUSTOM_LOWER &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 4) == CUSTOM_UPPER &&
              task_stack(ctx, child_addr, SWAP_LOWER, SWAP_UPPER, new_sp),
              "D1: child StackSwap hands back guest-written tc_SPLower/tc_SPUpper");
        (void)thunk_exec_StackSwap(ctx, &cpu);
        check(m68k_read32(ctx, STACKSWAP_STRUCT) == SWAP_LOWER &&
              m68k_read32(ctx, STACKSWAP_STRUCT + 4) == SWAP_UPPER &&
              task_stack(ctx, child_addr, CUSTOM_LOWER, CUSTOM_UPPER, old_sp),
              "D1: child swap-back restores guest-written tc_SPLower/tc_SPUpper");
        /* Restore bridge allocation bounds so the second entry check sees them. */
        m68k_write32(ctx, child_addr + 58, bottom);
        m68k_write32(ctx, child_addr + 62, top);
        state->stk_lower = state->stk_upper = 0;
    }
    state->run_cpu = NULL;
}

static void check_children(struct M68KEmuContext *ctx)
{
    const ULONG seg_link = 0x3200u;
    ULONG regs[8] = { 0 };
    ULONG first, second, port, first_stack, second_stack;

    reset(ctx);
    child_tags(ctx, ENTRY, MIN_CHILD_STACK, EXITCODE, 0);
    first = create_new(ctx);
    first_stack = live_block(MIN_CHILD_STACK);
    check(first && first_stack &&
          task_stack(ctx, first, first_stack, first_stack + MIN_CHILD_STACK, first_stack + MIN_CHILD_STACK - 20) &&
          dos_stack(ctx, first, MIN_CHILD_STACK, first_stack + MIN_CHILD_STACK),
          "CreateNewProc publishes a 16384-byte child before it runs");
    check(lookup(ctx, &pool[0].pr_Task) == first && dos_stack(ctx, first, MIN_CHILD_STACK, first_stack + MIN_CHILD_STACK),
          "FindTask by name preserves the pending CreateNewProc child's stack");

    raw32(ctx, seg_link, 0);
    regs[1] = NAME;
    regs[3] = seg_link >> 2;
    regs[4] = 32771;
    port = (ULONG)m68k_dos_CreateProc(ctx, regs);
    second = port ? port - M68K_PR_MSGPORT : 0;
    second_stack = live_block(ALIGNED_CHILD_STACK);
    check(second && second != first && second_stack &&
          task_stack(ctx, second, second_stack, second_stack + ALIGNED_CHILD_STACK, second_stack + ALIGNED_CHILD_STACK - 20) &&
          dos_stack(ctx, second, ALIGNED_CHILD_STACK, second_stack + ALIGNED_CHILD_STACK),
          "CreateProc publishes its own rounded stack through the returned port");
    check(lookup(ctx, &pool[1].pr_Task) == second &&
          task_stack(ctx, second, second_stack, second_stack + ALIGNED_CHILD_STACK, second_stack + ALIGNED_CHILD_STACK - 20),
          "FindTask by name preserves the pending CreateProc child's stack");

    guest_probe = check_child_entry;
    if (first)
        (void)run_child(0);
    if (second)
        (void)run_child(1);
    parent_runs();
    check(guest_runs == 3 && runs[0].entry == ENTRY && runs[1].entry == EXITCODE &&
          runs[2].entry == seg_link + 4, "the two child entries and the exit code reach the stack checks");
    check(freed_once(first_stack) && freed_once(second_stack) &&
          task_stack(ctx, first, 0, 0, 0) && dos_stack(ctx, first, 0, 0) &&
          task_stack(ctx, second, 0, 0, 0) && dos_stack(ctx, second, 0, 0),
          "after exit the Process shadows no longer refer to the freed stacks");
}

int main(void)
{
    static struct M68KEmuContext ctx;

    ctx.mem_size = MEMORY;
    ctx.mem = malloc(ctx.mem_size);
    assert(ctx.mem);
    active = &ctx;
    check_root_and_native(&ctx);
    check_children(&ctx);
    check(!heap_bad_frees && !vec_live(), "the fixture found no stray child frees or native records");
    free(ctx.mem);
    printf("process stack fields: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
