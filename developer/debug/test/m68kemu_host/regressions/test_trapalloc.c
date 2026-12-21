/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 *
 * Host regression for AmigaOS-compatible ExecBase->TaskTrapAlloc,
 * program tc_TrapAlloc/tc_TrapAble ownership, and Exec AllocTrap()/FreeTrap().
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int BOOL;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void *APTR;
#define TRUE 1
#define FALSE 0

#include "constants.inc"

struct Node { UBYTE ln_Type; };
struct MsgPort { int dummy; };
struct Screen { int dummy; };
struct DrawInfo { int dummy; };
struct TextFont { int dummy; };
struct ExecBase {
    /* Native AROS SysBase->TaskTrapAlloc is 0 */
    UWORD TaskTrapAlloc;
};
struct ETask { UWORD et_TrapAlloc; UWORD et_TrapAble; };
struct Task {
    struct Node tc_Node;
    UBYTE tc_Flags;
    /* Simulated native AROS TF_ETASK pointer halves read by a layout row */
    UWORD native_etask_lo;
    UWORD native_etask_hi;
    struct ETask etask;
};
struct Process {
    struct Task pr_Task;
    struct MsgPort pr_MsgPort;
    BPTR pr_CLI;
};

struct M68KFieldMap { int kind; };
struct M68KStructLayout {
    const char *name;
    ULONG m68k_size;
    UWORD shadow_type;
    const struct M68KFieldMap *fields;
};
struct M68KShadowEntry {
    ULONG m68k_addr;
    void *native_ptr;
    UWORD type;
    UBYTE saved_addr_only;
    BOOL streams_valid;
    BPTR stream_native[3];
    ULONG stream_handle[3];
    UBYTE exec_task;
};
struct M68KLibStub {
    ULONG m68k_addr;
};

#define ARENA 16384u
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    ULONG seg_start;
    char program_name[32];
    ULONG m68k_proc;
    ULONG m68k_argptr;
    struct Task *emu_task;
    BOOL main_task_reused;
    struct M68KShadowEntry shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    BOOL shadow_full_logged;
    struct M68KLibStub libs[4];
    int num_libs;
};

struct RowSpec { UWORD off, size; };
static const struct RowSpec execbase_rows[] = {
#include "execbase-rows.inc"
};
static const struct RowSpec task_rows[] = {
#include "task-rows.inc"
};
static const struct RowSpec process_rows[] = {
#include "process-rows.inc"
};

enum { FIELDS_EXECBASE = 1, FIELDS_TASK = 2, FIELDS_PROCESS = 3 };
static const struct M68KFieldMap execbase_fields_tag = { FIELDS_EXECBASE };
static const struct M68KFieldMap task_fields_tag = { FIELDS_TASK };
static const struct M68KFieldMap process_fields_tag = { FIELDS_PROCESS };

static struct M68KStructLayout execbase_layout = { "ExecBase", 632, 110, &execbase_fields_tag };
static struct M68KStructLayout task_layout = { "Task", 92, 42, &task_fields_tag };
static struct M68KStructLayout process_layout = { "Process", 228, 43, &process_fields_tag };
static struct M68KStructLayout port_layout = { "MsgPort", 34, 4, NULL };
static BOOL hide_task_layout;
static BOOL heap_fail;
static ULONG heap_pos;
static ULONG low_trap_count;
static struct Task *current_task;

static ULONG cpu_d[8];
static ULONG THUNK_D(int n) { return cpu_d[n]; }

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)ctx; (void)addr; (void)who;
    low_trap_count++;
}

static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    (void)ctx; (void)fmt;
}

static void fixture_bug(const char *fmt, ...)
{
    (void)fmt;
}
#define bug(...) fixture_bug(__VA_ARGS__)

#include "accessors.inc"

static struct Task *FindTask(const char *name)
{
    (void)name;
    return current_task;
}

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    if (!strcmp(name, "ExecBase"))
        return &execbase_layout;
    if (!strcmp(name, "Task"))
        return hide_task_layout ? NULL : &task_layout;
    if (!strcmp(name, "Process"))
        return &process_layout;
    if (!strcmp(name, "MsgPort"))
        return &port_layout;
    return NULL;
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG req)
{
    (void)req;
    if (heap_fail)
        return 0;
    size = (size + 7u) & ~7u;
    if (heap_pos + size > ctx->mem_size)
        return 0;
    const ULONG p = heap_pos;
    heap_pos += size;
    /* Deliberately leave bytes dirty (0xA5), matching production HeapAlloc. */
    memset(ctx->mem + p, 0xA5, size);
    return p;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx; (void)addr; (void)size;
}

static void sync_fields(struct M68KEmuContext *ctx, const struct M68KFieldMap *fields,
                        ULONG m68k_addr, void *native)
{
    if (!fields || !native)
        return;
    if (fields->kind == FIELDS_EXECBASE)
    {
        for (size_t i = 0; i < sizeof(execbase_rows) / sizeof(execbase_rows[0]); i++)
        {
            UWORD off = execbase_rows[i].off;
            UWORD sz = execbase_rows[i].size;
            if (off == M68K_EXECBASE_TASKTRAPALLOC && sz == 2)
            {
                const struct ExecBase *eb = native;
                m68k_write16(ctx, m68k_addr + off, eb->TaskTrapAlloc);
            }
            else if (m68k_in_mem(ctx, m68k_addr + off, sz))
                memset(ctx->mem + m68k_addr + off, 0, sz);
        }
        return;
    }
    if (fields->kind == FIELDS_TASK || fields->kind == FIELDS_PROCESS)
    {
        size_t n = (fields->kind == FIELDS_TASK)
            ? sizeof(task_rows) / sizeof(task_rows[0])
            : sizeof(process_rows) / sizeof(process_rows[0]);
        /* Emulate sync_fields() reading each Task/Process layout row from the native AROS Task.
           If tc_TrapAlloc (34) or tc_TrapAble (36) is still in the layout, write the
           corresponding words from native ETask pointer storage. */
        for (size_t i = 0; i < n; i++)
        {
            const struct RowSpec *row = (fields->kind == FIELDS_TASK) ? &task_rows[i] : &process_rows[i];
            UWORD off = row->off;
            UWORD sz = row->size;
            if (sz == 2 && (off == M68K_TC_TRAPALLOC || off == M68K_TC_TRAPABLE))
            {
                const struct Task *t = native;
                const UWORD word = (off == M68K_TC_TRAPALLOC) ? t->native_etask_lo : t->native_etask_hi;
                m68k_write16(ctx, m68k_addr + off, word);
            }
            else if (m68k_in_mem(ctx, m68k_addr + off, sz))
                memset(ctx->mem + m68k_addr + off, 0, sz);
        }
    }
}

static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                        ULONG m68k_addr, void *native)
{
    if (!layout)
        return;
    sync_fields(ctx, layout->fields, m68k_addr, native);
}

static void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG m, struct Screen *s) { (void)ctx; (void)m; (void)s; }
static void m68k_drawinfo_extras(struct M68KEmuContext *ctx, ULONG m, struct DrawInfo *d) { (void)ctx; (void)m; (void)d; }
static void m68k_textfont_extras(struct M68KEmuContext *ctx, ULONG m, struct TextFont *f) { (void)ctx; (void)m; (void)f; }

static void m68k_task_stack(struct M68KEmuContext *ctx, ULONG mtask, struct Task *task)
{
    (void)ctx; (void)mtask; (void)task;
}

static void m68k_process_streams(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    (void)ctx; (void)mproc; (void)task;
}

static void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    (void)ctx; (void)mproc; (void)task;
}

static void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc)
{
    (void)ctx; (void)mproc; (void)proc;
}

static void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{
    (void)ctx; (void)mproc; (void)task;
}

static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG m68k)
{
    (void)ctx; (void)task; (void)m68k;
}

/* Native AROS AllocTrap / FreeTrap doubles (using native `long` just like
   rom/exec/alloctrap.c and freetrap.c on LP64, guarded against shift UB so
   sanitized fail-before runs finish cleanly). */
static unsigned native_alloc_calls;
static unsigned native_free_calls;

static LONG AllocTrap(long trapNum)
{
    native_alloc_calls++;
    if (!current_task)
        return -1;
    const UWORD mask = current_task->etask.et_TrapAlloc;
    if (trapNum < 0)
    {
        for (int b = 0; b < 16; b++)
        {
            if (!(mask & (1u << b)))
            {
                current_task->etask.et_TrapAlloc = (UWORD)(mask | (1u << b));
                return b;
            }
        }
        return -1;
    }
    if (trapNum >= 16)
        return -1;
    if (mask & (1u << trapNum))
        return -1;
    current_task->etask.et_TrapAlloc = (UWORD)(mask | (1u << trapNum));
    return (LONG)trapNum;
}

static void FreeTrap(long trapNum)
{
    native_free_calls++;
    if (trapNum < 0 || trapNum >= 16 || !current_task)
        return;
    current_task->etask.et_TrapAlloc = (UWORD)(current_task->etask.et_TrapAlloc & ~(1u << trapNum));
}

#include "process.inc"
#include "shadow_create.inc"
#include "initial.inc"

/* Generated AllocTrap/FreeTrap thunks do not use ctx; suppress unused-parameter
   only around the extracted production API functions. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "api.inc"
#pragma GCC diagnostic pop

static unsigned g_checks;
static unsigned g_failures;

static void check(int cond, const char *msg)
{
    g_checks++;
    if (!cond)
    {
        g_failures++;
        printf("FAIL: %s\n", msg);
    }
}

static int execbase_row_has(UWORD off)
{
    for (size_t i = 0; i < sizeof(execbase_rows) / sizeof(execbase_rows[0]); i++)
        if (execbase_rows[i].off == off)
            return 1;
    return 0;
}

static int task_row_has(UWORD off)
{
    for (size_t i = 0; i < sizeof(task_rows) / sizeof(task_rows[0]); i++)
        if (task_rows[i].off == off)
            return 1;
    return 0;
}

static int proc_row_has(UWORD off)
{
    for (size_t i = 0; i < sizeof(process_rows) / sizeof(process_rows[0]); i++)
        if (process_rows[i].off == off)
            return 1;
    return 0;
}

static ULONG call_alloc(struct M68KEmuContext *ctx, ULONG arg)
{
    cpu_d[0] = arg;
    return (ULONG)API_ALLOC_TRAP(ctx, cpu_d);
}

static void call_free(struct M68KEmuContext *ctx, ULONG arg)
{
    cpu_d[0] = arg;
    (void)API_FREE_TRAP(ctx, cpu_d);
}

static UBYTE g_arena[ARENA];
static struct ExecBase g_sysbase;
#define M68K_SYSBASE 0x0800u

static void init_env(struct M68KEmuContext *ctx, struct Process *root,
                     UWORD et_lo, UWORD et_hi)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0xA5, sizeof(g_arena));
    memset(root, 0, sizeof(*root));
    memset(&g_sysbase, 0, sizeof(g_sysbase));
    g_sysbase.TaskTrapAlloc = 0x0000; /* native AROS default */
    root->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    root->pr_Task.tc_Flags = 0x08; /* TF_ETASK */
    root->pr_Task.native_etask_lo = et_lo;
    root->pr_Task.native_etask_hi = et_hi;
    root->pr_Task.etask.et_TrapAlloc = 0x0000;
    root->pr_Task.etask.et_TrapAble = 0x0000;

    ctx->mem = g_arena;
    ctx->mem_size = ARENA;
    ctx->low_guard = TRUE;
    ctx->emu_task = &root->pr_Task;

    hide_task_layout = FALSE;
    heap_fail = FALSE;
    heap_pos = 0x1000;
    low_trap_count = 0;
    native_alloc_calls = 0;
    native_free_calls = 0;
    current_task = &root->pr_Task;

    (void)initial_execbase_and_proc(ctx, M68K_SYSBASE, &g_sysbase);
}

/* Group 1: layout rows removed, ExecBase->TaskTrapAlloc and all Task/Process shadows
   start at 0x8000/0x0000 (AmigaOS 3.2.3 defaults), TF_ETASK halves never leak, and
   direct program writes survive FindTask() / shadow_create() refreshes. */
static void test_layout_and_defaults(void)
{
    unsigned before = g_failures;
    struct M68KEmuContext ctx;
    static struct Process root;
    struct Process child, cli_proc;
    struct Task plain, pid_task;

    check(!execbase_row_has(M68K_EXECBASE_TASKTRAPALLOC),
          "ExecBase layout has no row for TaskTrapAlloc");
    check(!task_row_has(M68K_TC_TRAPALLOC), "Task layout has no row for tc_TrapAlloc");
    check(!task_row_has(M68K_TC_TRAPABLE), "Task layout has no row for tc_TrapAble");
    check(!proc_row_has(M68K_TC_TRAPALLOC), "Process layout has no row for tc_TrapAlloc");
    check(!proc_row_has(M68K_TC_TRAPABLE), "Process layout has no row for tc_TrapAble");

    init_env(&ctx, &root, 0x7DB0, 0x0039);
    {
        const ULONG root_m = ctx.m68k_proc;
        check(m68k_read16(&ctx, M68K_SYSBASE + M68K_EXECBASE_TASKTRAPALLOC) == 0x8000u,
              "ExecBase->TaskTrapAlloc starts at 0x8000 despite native AROS 0x0000");
        m68k_write16(&ctx, M68K_SYSBASE + M68K_EXECBASE_ATTNFLAGS, M68K_ATTNFLAGS_040FPU);
        shadow_sync(&ctx, &execbase_layout, M68K_SYSBASE, &g_sysbase);
        check(m68k_read16(&ctx, M68K_SYSBASE + M68K_EXECBASE_ATTNFLAGS) == M68K_ATTNFLAGS_040FPU,
              "ExecBase re-sync preserves the CPU's AttnFlags");
        check(m68k_read16(&ctx, M68K_SYSBASE + M68K_EXECBASE_TASKTRAPALLOC) == 0x8000u,
              "ExecBase re-sync does not overwrite TaskTrapAlloc with native 0x0000");

        check(root_m != 0, "root Process shadow created");
        check(m68k_read16(&ctx, root_m + M68K_TC_TRAPALLOC) == 0x8000u,
              "root tc_TrapAlloc starts at 0x8000 on dirty heap (no ETask pointer half)");
        check(m68k_read16(&ctx, root_m + M68K_TC_TRAPABLE) == 0x0000u,
              "root tc_TrapAble starts at 0x0000 on dirty heap (no ETask pointer half)");

        check(m68k_process_of(&ctx, &root.pr_Task) == root_m, "root FindTask refresh keeps identity");
        check(m68k_read16(&ctx, root_m + M68K_TC_TRAPALLOC) == 0x8000u &&
              m68k_read16(&ctx, root_m + M68K_TC_TRAPABLE) == 0x0000u,
              "root refresh preserves 0x8000/0x0000 without copying native ETask halves");

        /* Reference FINDTASK_ABLE: direct writes survive FindTask(NULL) */
        m68k_write16(&ctx, root_m + M68K_TC_TRAPALLOC, 0x9234u);
        m68k_write16(&ctx, root_m + M68K_TC_TRAPABLE, 0x0008u);
        (void)m68k_process_of(&ctx, &root.pr_Task);
        check(m68k_read16(&ctx, root_m + M68K_TC_TRAPALLOC) == 0x9234u &&
              m68k_read16(&ctx, root_m + M68K_TC_TRAPABLE) == 0x0008u,
              "program writes to root tc_TrapAlloc/tc_TrapAble survive FindTask refresh");
        check(root.pr_Task.etask.et_TrapAlloc == 0 && root.pr_Task.etask.et_TrapAble == 0 &&
              root.pr_Task.native_etask_lo == 0x7DB0 && root.pr_Task.native_etask_hi == 0x0039,
              "program writes never touch native root Task or ETask");

        memset(&child, 0, sizeof(child));
        child.pr_Task.tc_Node.ln_Type = NT_PROCESS;
        child.pr_Task.tc_Flags = 0x08;
        child.pr_Task.native_etask_lo = 0x3CE0;
        child.pr_Task.native_etask_hi = 0x003A;
        const ULONG child_m = m68k_process_of(&ctx, &child.pr_Task);
        check(child_m && child_m != root_m, "child Process gets its own shadow");
        check(m68k_read16(&ctx, child_m + M68K_TC_TRAPALLOC) == 0x8000u &&
              m68k_read16(&ctx, child_m + M68K_TC_TRAPABLE) == 0x0000u,
              "child tc_TrapAlloc/tc_TrapAble start at 0x8000/0x0000");
        m68k_write16(&ctx, child_m + M68K_TC_TRAPALLOC, 0x80A5u);
        m68k_write16(&ctx, child_m + M68K_TC_TRAPABLE, 0x005Au);
        check(m68k_process_of(&ctx, &child.pr_Task) == child_m &&
              m68k_read16(&ctx, child_m + M68K_TC_TRAPALLOC) == 0x80A5u &&
              m68k_read16(&ctx, child_m + M68K_TC_TRAPABLE) == 0x005Au,
              "child tc_TrapAlloc/tc_TrapAble survive FindTask refresh");

        memset(&plain, 0, sizeof(plain));
        plain.tc_Node.ln_Type = 1; /* NT_TASK */
        plain.tc_Flags = 0x08;
        plain.native_etask_lo = 0xBEEF;
        plain.native_etask_hi = 0xDEAD;
        {
            const ULONG plain_m = m68k_process_of(&ctx, &plain);
            check(plain_m && plain_m != root_m && plain_m != child_m, "plain Task gets its own shadow");
            check(m68k_read16(&ctx, plain_m + M68K_TC_TRAPALLOC) == 0x8000u &&
                  m68k_read16(&ctx, plain_m + M68K_TC_TRAPABLE) == 0x0000u,
                  "plain Task tc_TrapAlloc/tc_TrapAble start at 0x8000/0x0000");
        }
    }

    /* Generic Task and Process shadows, including the path used by FindCliProc. */
    memset(&pid_task, 0, sizeof(pid_task));
    pid_task.tc_Node.ln_Type = 1;
    pid_task.tc_Flags = 0x08;
    pid_task.native_etask_lo = 0x1357;
    pid_task.native_etask_hi = 0x2468;
    {
        const ULONG pid_m = shadow_create(&ctx, &task_layout, &pid_task);
        check(pid_m && m68k_read16(&ctx, pid_m + M68K_TC_TRAPALLOC) == 0x8000u &&
              m68k_read16(&ctx, pid_m + M68K_TC_TRAPABLE) == 0x0000u &&
              m68k_read32(&ctx, pid_m + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
              "shadow_create(Task) initializes tc_TrapAlloc=0x8000, tc_TrapAble=0, tc_TrapCode=fault stub");
        m68k_write16(&ctx, pid_m + M68K_TC_TRAPALLOC, 0x8010u);
        m68k_write32(&ctx, pid_m + M68K_TC_TRAPCODE, 0x00023456u);
        check(shadow_create(&ctx, &task_layout, &pid_task) == pid_m &&
              m68k_read16(&ctx, pid_m + M68K_TC_TRAPALLOC) == 0x8010u &&
              m68k_read32(&ctx, pid_m + M68K_TC_TRAPCODE) == 0x00023456u,
              "shadow_create(Task) reuse preserves existing tc_TrapAlloc and tc_TrapCode");
    }

    memset(&cli_proc, 0, sizeof(cli_proc));
    cli_proc.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    cli_proc.pr_Task.tc_Flags = 0x08;
    cli_proc.pr_Task.native_etask_lo = 0x4321;
    cli_proc.pr_Task.native_etask_hi = 0x8765;
    {
        const ULONG cli_m = shadow_create(&ctx, &process_layout, &cli_proc);
        check(cli_m && m68k_read16(&ctx, cli_m + M68K_TC_TRAPALLOC) == 0x8000u &&
              m68k_read16(&ctx, cli_m + M68K_TC_TRAPABLE) == 0x0000u &&
              m68k_read32(&ctx, cli_m + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB,
              "shadow_create(Process) initializes tc_TrapAlloc=0x8000, tc_TrapAble=0, tc_TrapCode=fault stub");
        m68k_write16(&ctx, cli_m + M68K_TC_TRAPALLOC, 0x8040u);
        m68k_write32(&ctx, cli_m + M68K_TC_TRAPCODE, 0x00034568u);
        check(shadow_create(&ctx, &process_layout, &cli_proc) == cli_m &&
              m68k_read16(&ctx, cli_m + M68K_TC_TRAPALLOC) == 0x8040u &&
              m68k_read32(&ctx, cli_m + M68K_TC_TRAPCODE) == 0x00034568u,
              "shadow_create(Process) reuse preserves existing tc_TrapAlloc and tc_TrapCode");
    }

    printf("GROUP layout-and-defaults: %u failed\n", g_failures - before);
}

/* Group 2: Reference ANY_SEQ: AllocTrap(-1) allocates 14 down to 0 (15 traps),
   first_mask=0xC000, full_mask=0xFFFF, next=-1, FreeTrap restores 0x8000. */
static void test_alloctrap_any(void)
{
    unsigned before = g_failures;
    struct M68KEmuContext ctx;
    static struct Process root;
    ULONG seen_mask = 0x8000u;
    ULONG got[15] = {0};
    int seq_exact = 1;
    int all_reflected = 1;
    UWORD first_mask = 0;

    init_env(&ctx, &root, 0x7DB0, 0x0039);

    for (int i = 0; i < 15; i++)
    {
        ULONG expect = (ULONG)(14 - i);
        ULONG r = call_alloc(&ctx, 0xFFFFFFFFu);
        got[i] = r;
        if (i == 0)
            first_mask = m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC);
        if (r != expect)
            seq_exact = 0;
        if (r < 16u)
            seen_mask |= (1u << r);
        if (m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) != (UWORD)seen_mask)
            all_reflected = 0;
    }

    check(seq_exact, "AllocTrap(-1) returns 14 down to 0 (15 traps) on fresh task");
    check(first_mask == 0xC000u, "first AllocTrap(-1) sets bit 14 giving mask 0xC000");
    check(all_reflected && m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0xFFFFu,
          "program tc_TrapAlloc reflects every AllocTrap(-1) bit up to 0xFFFF");
    check(call_alloc(&ctx, 0xFFFFFFFFu) == 0xFFFFFFFFu,
          "16th AllocTrap(-1) returns -1 when all 15 user traps are allocated");
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0xFFFFu,
          "exhausted AllocTrap(-1) leaves tc_TrapAlloc at 0xFFFF");

    /* Free all 15 traps and check mask restores to 0x8000. */
    int free_ok = 1;
    for (int i = 0; i < 15; i++)
    {
        if (got[i] < 16u)
        {
            call_free(&ctx, got[i]);
            seen_mask &= ~(1u << got[i]);
            if (m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) != (UWORD)seen_mask)
                free_ok = 0;
        }
        else
            free_ok = 0;
    }
    check(free_ok && m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "FreeTrap() on the 15 allocated traps restores tc_TrapAlloc to 0x8000");
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPABLE) == 0,
          "AllocTrap/FreeTrap never modify tc_TrapAble");
    check(native_alloc_calls == 0 && native_free_calls == 0 &&
          root.pr_Task.etask.et_TrapAlloc == 0,
          "AllocTrap/FreeTrap never call native Exec or touch native ETask");

    printf("GROUP alloctrap-any: %u failed\n", g_failures - before);
}

/* Group 3: specific AllocTrap(3), duplicate refusal, FreeTrap(-1),
   AllocTrap(15) refused on fresh task, any negative AllocTrap(-2/-100/INT32_MIN)
   allocating the highest free trap, out-of-range bounds, explicit FreeTrap(15),
   and direct program mask writes. */
static void test_specific_and_bounds(void)
{
    unsigned before = g_failures;
    struct M68KEmuContext ctx;
    static struct Process root;

    init_env(&ctx, &root, 0x7DB0, 0x0039);
    m68k_write16(&ctx, ctx.m68k_proc + M68K_TC_TRAPABLE, 0x0008);

    /* Reference SPEC3 */
    check(call_alloc(&ctx, 3) == 3 &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8008u,
          "AllocTrap(3) returns 3 and updates mask to 0x8008");
    check(call_alloc(&ctx, 3) == 0xFFFFFFFFu &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8008u,
          "duplicate AllocTrap(3) returns -1 without altering mask");
    call_free(&ctx, 0xFFFFFFFFu);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8008u,
          "FreeTrap(-1) leaves tc_TrapAlloc at 0x8008");
    call_free(&ctx, 3);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "FreeTrap(3) restores tc_TrapAlloc to 0x8000");
    call_free(&ctx, 3);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "double FreeTrap(3) is a safe no-op");
    check(call_alloc(&ctx, 3) == 3 &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8008u,
          "AllocTrap(3) succeeds again after FreeTrap(3)");
    call_free(&ctx, 3);

    /* AllocTrap(15) refused on fresh task; any negative number means "any"
       (matching native AROS alloctrap.c), allocating from 14 down to 0. */
    check(call_alloc(&ctx, 15) == 0xFFFFFFFFu &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "AllocTrap(15) is refused with -1 on a fresh task (bit 15 reserved)");
    check(call_alloc(&ctx, (ULONG)(LONG)-2) == 14 &&
          call_alloc(&ctx, (ULONG)(LONG)-100) == 13 &&
          call_alloc(&ctx, 0x80000000u) == 12 &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0xF000u,
          "AllocTrap(-2/-100/INT32_MIN) allocate highest free traps 14, 13, 12");
    call_free(&ctx, 14);
    call_free(&ctx, 13);
    call_free(&ctx, 12);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "FreeTrap(14/13/12) restores mask to 0x8000");

    /* Out-of-range FreeTrap and AllocTrap(>=16) */
    call_free(&ctx, (ULONG)(LONG)-2);
    call_free(&ctx, 16);
    call_free(&ctx, 31);
    call_free(&ctx, 32);
    call_free(&ctx, 0x7FFFFFFFu);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "out-of-range FreeTrap values leave tc_TrapAlloc untouched");
    check(call_alloc(&ctx, 16) == 0xFFFFFFFFu &&
          call_alloc(&ctx, 31) == 0xFFFFFFFFu &&
          call_alloc(&ctx, 32) == 0xFFFFFFFFu &&
          call_alloc(&ctx, 0x7FFFFFFFu) == 0xFFFFFFFFu &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "AllocTrap(>=16) returns -1 without modifying tc_TrapAlloc");

    /* Explicit FreeTrap(15) releases bit 15 and allows AllocTrap(15) */
    call_free(&ctx, 15);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x0000u &&
          call_alloc(&ctx, 15) == 15 &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "FreeTrap(15) clears bit 15 and allows explicit AllocTrap(15)");

    /* Direct program mask update is observed by AllocTrap(-1) and AllocTrap(n). */
    m68k_write16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC, 0xFFFB); /* only bit 2 free */
    check(call_alloc(&ctx, 0xFFFFFFFFu) == 2 &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0xFFFFu,
          "AllocTrap(-1) selects the sole free bit 2 left by program write");
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPABLE) == 0x0008u,
          "tc_TrapAble value stays intact across all AllocTrap/FreeTrap calls");
    check(native_alloc_calls == 0 && native_free_calls == 0 &&
          root.pr_Task.etask.et_TrapAlloc == 0,
          "specific/bounds tests never call native Exec or touch native ETask");

    printf("GROUP specific-and-bounds: %u failed\n", g_failures - before);
}

/* Group 4: Reference CHILD: parent, child, and plain Task keep independent 0x8000 pools. */
static void test_task_isolation(void)
{
    unsigned before = g_failures;
    struct M68KEmuContext ctx;
    static struct Process root, child;
    static struct Task plain;
    ULONG child_m, plain_m;

    init_env(&ctx, &root, 0x7DB0, 0x0039);
    memset(&child, 0, sizeof(child));
    child.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    child.pr_Task.tc_Flags = 0x08;
    child.pr_Task.native_etask_lo = 0x3CE0;
    child.pr_Task.native_etask_hi = 0x003A;
    memset(&plain, 0, sizeof(plain));
    plain.tc_Node.ln_Type = 1;
    plain.tc_Flags = 0x08;
    plain.native_etask_lo = 0x1122;
    plain.native_etask_hi = 0x3344;

    /* Parent allocates trap 3 -> 0x8008 */
    current_task = &root.pr_Task;
    check(call_alloc(&ctx, 3) == 3 &&
          m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8008u,
          "parent AllocTrap(3) succeeds with mask 0x8008");

    /* Child starts at 0x8000, AllocTrap(-1) -> 14 (0xC000), FreeTrap(14) -> 0x8000 */
    current_task = &child.pr_Task;
    child_m = m68k_process_of(&ctx, &child.pr_Task);
    check(child_m && m68k_read16(&ctx, child_m + M68K_TC_TRAPALLOC) == 0x8000u &&
          m68k_read16(&ctx, child_m + M68K_TC_TRAPABLE) == 0x0000u,
          "child starts at init_alloc=0x8000 init_able=0x0000");
    check(call_alloc(&ctx, 0xFFFFFFFFu) == 14 &&
          m68k_read16(&ctx, child_m + M68K_TC_TRAPALLOC) == 0xC000u,
          "child AllocTrap(-1) returns 14 and sets mask to 0xC000");
    call_free(&ctx, 14);
    check(m68k_read16(&ctx, child_m + M68K_TC_TRAPALLOC) == 0x8000u,
          "child FreeTrap(14) restores mask to 0x8000");

    /* Plain Task starts at 0x8000 and allocates trap 7 -> 0x8080 */
    current_task = &plain;
    check(call_alloc(&ctx, 7) == 7, "plain Task AllocTrap(7) succeeds");
    plain_m = m68k_process_of(&ctx, &plain);
    check(plain_m && m68k_read16(&ctx, plain_m + M68K_TC_TRAPALLOC) == 0x8080u,
          "plain Task tc_TrapAlloc shows 0x8080 after FindTask refresh");

    /* Parent still holds 0x8008; freeing 3 restores 0x8000 without touching others */
    current_task = &root.pr_Task;
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8008u,
          "parent tc_TrapAlloc stayed 0x8008 across child and plain Task work");
    call_free(&ctx, 3);
    check(m68k_read16(&ctx, ctx.m68k_proc + M68K_TC_TRAPALLOC) == 0x8000u,
          "parent FreeTrap(3) restores parent mask to 0x8000");
    check(m68k_read16(&ctx, child_m + M68K_TC_TRAPALLOC) == 0x8000u &&
          m68k_read16(&ctx, plain_m + M68K_TC_TRAPALLOC) == 0x8080u,
          "parent FreeTrap(3) leaves child and plain Task masks untouched");
    check(native_alloc_calls == 0 && native_free_calls == 0 &&
          root.pr_Task.etask.et_TrapAlloc == 0 &&
          child.pr_Task.etask.et_TrapAlloc == 0 &&
          plain.etask.et_TrapAlloc == 0,
          "multi-task isolation never touches native tasks or native Exec");

    printf("GROUP task-isolation: %u failed\n", g_failures - before);
}

static void test_reserved_root_allocation(void)
{
    struct M68KEmuContext ctx;
    static struct Process launcher_task;
    static struct Task new_root;
    const ULONG guarded_root = 0x0200;

    init_env(&ctx, &launcher_task, 0x7DB0, 0x0039);
    ctx.emu_task = &new_root;
    /* A guarded address makes prechecking the stale root slot visible. */
    shadow_remove(&ctx, ctx.m68k_proc);
    shadow_register(&ctx, guarded_root, current_task, task_layout.shadow_type);
    ctx.m68k_proc = guarded_root;
    check(call_alloc(&ctx, 3) == 3,
          "AllocTrap uses the launcher's own shadow after root handoff");
    ULONG launcher = m68k_process_of(&ctx, current_task);
    check(launcher && launcher != guarded_root &&
          m68k_read16(&ctx, launcher + M68K_TC_TRAPALLOC) == 0x8008u,
          "root handoff leaves the reserved slot out of allocation");
}

/* Group 5: missing layout, OOM, and low-memory guard refusals fail safely. */
static void test_refusals_and_guards(void)
{
    unsigned before = g_failures;
    struct M68KEmuContext ctx;
    static struct Process root, oom_child;

    init_env(&ctx, &root, 0x7DB0, 0x0039);

    /* Missing Task layout */
    hide_task_layout = TRUE;
    check(call_alloc(&ctx, 0xFFFFFFFFu) == 0xFFFFFFFFu &&
          call_alloc(&ctx, 4) == 0xFFFFFFFFu,
          "AllocTrap returns -1 when Task layout is unavailable");
    call_free(&ctx, 4);
    hide_task_layout = FALSE;

    /* An invalid request from an unseen task must not project a shadow. */
    {
        static struct Task unseen;
        memset(&unseen, 0, sizeof(unseen));
        unseen.tc_Node.ln_Type = 1;
        current_task = &unseen;
        UWORD shadows = ctx.num_shadows;
        check(call_alloc(&ctx, 16) == 0xFFFFFFFFu && ctx.num_shadows == shadows,
              "AllocTrap(16) refuses an unseen task without creating a shadow");
    }

    /* Unseen child when heap is out of memory */
    memset(&oom_child, 0, sizeof(oom_child));
    oom_child.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    current_task = &oom_child.pr_Task;
    heap_fail = TRUE;
    check(call_alloc(&ctx, 0xFFFFFFFFu) == 0xFFFFFFFFu &&
          call_alloc(&ctx, 2) == 0xFFFFFFFFu,
          "AllocTrap returns -1 when new Task shadow allocation fails");
    call_free(&ctx, 2);
    heap_fail = FALSE;

    /* Guarded shadow address below 0x400 must fail without triggering low-write trap */
    {
        static struct Task guarded;
        memset(&guarded, 0, sizeof(guarded));
        guarded.tc_Node.ln_Type = 1;
        shadow_register(&ctx, 0x0200, &guarded, task_layout.shadow_type);
        current_task = &guarded;
        low_trap_count = 0;
        check(call_alloc(&ctx, 0xFFFFFFFFu) == 0xFFFFFFFFu &&
              call_alloc(&ctx, 1) == 0xFFFFFFFFu,
              "AllocTrap refuses guarded shadow below 0x400");
        call_free(&ctx, 1);
        check(low_trap_count == 0, "refused low-memory shadow triggers no low-write trap");
    }

    /* Out-of-bounds shadow address straddling arena end */
    {
        static struct Task oob;
        memset(&oob, 0, sizeof(oob));
        oob.tc_Node.ln_Type = 1;
        shadow_register(&ctx, ARENA - M68K_TC_TRAPALLOC - 1, &oob, task_layout.shadow_type);
        current_task = &oob;
        low_trap_count = 0;
        check(call_alloc(&ctx, 0xFFFFFFFFu) == 0xFFFFFFFFu &&
              call_alloc(&ctx, 1) == 0xFFFFFFFFu,
              "AllocTrap refuses shadow whose tc_TrapAlloc straddles arena end");
        call_free(&ctx, 1);
        check(low_trap_count == 0, "out-of-bounds shadow triggers no low-write trap");
    }

    printf("GROUP refusals-and-guards: %u failed\n", g_failures - before);
}

int main(void)
{
    test_layout_and_defaults();
    test_alloctrap_any();
    test_specific_and_bounds();
    test_task_isolation();
    test_refusals_and_guards();
    test_reserved_root_allocation();
    printf("trapalloc: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
