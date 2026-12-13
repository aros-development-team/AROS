/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <exec/types.h>

using BPTR = uintptr_t;
#define BNULL 0
#define ERROR_BAD_NUMBER 115
#include "constants.inc"
#include "m68kemu_offsets.h"

struct Node { UBYTE ln_Type; BYTE ln_Pri; const char *ln_Name; };
struct Task { Node tc_Node; void *tc_UserData; };
struct MsgPort { int unused; };
struct Process { Task pr_Task; BPTR pr_CLI, pr_CIS, pr_COS, pr_CES, pr_CurrentDir; MsgPort pr_MsgPort; };
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct M68KStructLayout { UWORD shadow_type; };
struct Library { unsigned lib_OpenCnt; };
struct M68KEmuLibBase { Library lib; };
struct M68KTaskState
{
    Task *task;
    void *cur_cpu, *run_cpu;
    ULONG stk_lower, stk_upper;
    BPTR home_borrowed;
    ULONG handler_port[2];
    BOOL running;
    int semsig, nstash;
    void *stash[16];
};
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, num_shadows, num_handles;
    void **handles;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
        UBYTE streams_valid, exec_task, curdir_valid;
        BPTR curdir_native;
        BPTR stream_native[3];
        ULONG stream_handle[3], child_stack_lower, child_stack_upper;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    ULONG m68k_proc, m68k_argptr, m68k_sysbase, seg_start, stack_bottom, stack_top;
    Task *emu_task, *this_task, *eng_caller;
    struct { Task *owner; } gil;
    void *input_handlers;
    M68KTaskState tasks[M68KEMU_MAX_TASKS], orphan;
    M68KEmuLibBase *emuBase;
    unsigned alive, num_children;
    BOOL low_guard, shadow_full_logged, faulted, running, eng_run, eng_active;
    char program_name[32];
};

static constexpr ULONG TASK = 0x1000, NAME = 0x1300, MEMLIST = 0x1400;
static constexpr ULONG LOWER = 0x2000, UPPER = 0x2800, SP = 0x273a;
static constexpr ULONG ENTRY = 0x3000, FINAL = 0x3010, TRAP_HANDLER = 0x3020;
static constexpr ULONG MEMENTRY = TASK + 74, PAYLOAD = 0xcafea581, SIGNAL = 1u << 12;
static constexpr BYTE PRI = -3;
static const char name[] = "worker";
static UBYTE arena[0x5000];
static M68KEmuContext ctx;
static M68KEmuLibBase base;
static Process parent, worker;
static Task *current, *signal_task;
static M68KStructLayout task_layout{1}, process_layout{2}, port_layout{4};
static LONG (*native_entry)();
static unsigned checks, failures, allocs, live_allocs, creates, guest_allocs, guest_frees, destroys;
static unsigned entries, finals, drops, priority_calls, lock_depth;
static ULONG signal_mask;
static BOOL fail_alloc, fail_create, remove_self, fault_entry;

struct MockHeapAlloc { ULONG addr, size; bool live; };
static MockHeapAlloc mock_allocs[3];
static unsigned mock_alloc_count;
static bool poison_frees, free_saw_shadow_live, free_saw_ts_live;
static constexpr UBYTE FREED = 0xDD;

static void check(bool pass, const char *description)
{
    checks++;
    if (!pass)
    {
        std::printf("FAIL: %s\n", description);
        failures++;
    }
}

static char last_log[256];
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { std::abort(); }
static void m68k_log(M68KEmuContext *, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(last_log, sizeof(last_log), fmt, ap);
    va_end(ap);
}
#include "accessors.inc"
#include "registry.inc"

static void *AllocVec(size_t size, ULONG)
{
    ++allocs;
    if (fail_alloc)
        return nullptr;
    void *p = std::calloc(1, size);
    if (!p)
        std::abort();
    ++live_allocs;
    return p;
}

static void FreeVec(void *p)
{
    if (!p)
        return;
    assert(live_allocs);
    --live_allocs;
    std::free(p);
}

static ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG, ULONG)
{
    ++guest_allocs;
    return 0x4000;
}

static M68KTaskState *m68k_ts_find(M68KEmuContext *, Task *);

static void M68KEmu_HeapFree(M68KEmuContext *context, ULONG addr, ULONG size)
{
    ++guest_frees;
    if (addr == TASK)
    {
        if (shadow_lookup(context, TASK))
            free_saw_shadow_live = true;
        if (m68k_ts_find(context, &worker.pr_Task))
            free_saw_ts_live = true;
    }
    if (poison_frees)
        std::memset(context->mem + addr, FREED, size);
}

static void mock_heap_add(ULONG addr, ULONG size)
{
    assert(mock_alloc_count < sizeof(mock_allocs) / sizeof(mock_allocs[0]));
    mock_allocs[mock_alloc_count++] = { addr, size, true };
}

static BOOL M68KEmu_HeapIsExact(const M68KEmuContext *, ULONG addr, ULONG size)
{
    for (unsigned i = 0; i < mock_alloc_count; ++i)
        if (mock_allocs[i].live && mock_allocs[i].addr == addr && mock_allocs[i].size == size)
            return TRUE;
    return FALSE;
}

static BOOL M68KEmu_HeapFreeExact(M68KEmuContext *context, ULONG addr, ULONG size)
{
    for (unsigned i = 0; i < mock_alloc_count; ++i)
        if (mock_allocs[i].live && mock_allocs[i].addr == addr && mock_allocs[i].size == size)
        {
            mock_allocs[i].live = false;
            M68KEmu_HeapFree(context, addr, size);
            return TRUE;
        }
    return FALSE;
}

static Task *FindTask(CONST_STRPTR query)
{
    if (!query)
        return current;
    if (native_entry && !std::strcmp(query, worker.pr_Task.tc_Node.ln_Name))
        return &worker.pr_Task;
    return nullptr;
}

static const M68KStructLayout *shadow_find_layout(const char *layout)
{
    if (!std::strcmp(layout, "Task"))
        return &task_layout;
    if (!std::strcmp(layout, "Process"))
        return &process_layout;
    if (!std::strcmp(layout, "MsgPort"))
        return &port_layout;
    return nullptr;
}

static void shadow_sync(M68KEmuContext *context, const M68KStructLayout *, ULONG addr, void *native)
{
    auto *task = static_cast<Task *>(native);
    context->mem[addr + M68K_TASK_TYPE] = task->tc_Node.ln_Type;
    context->mem[addr + M68K_TASK_PRI] = task->tc_Node.ln_Pri;
    m68k_write32(context, addr + M68K_TASK_NAME, 0);
}

static void Forbid() {}
static void Permit() {}
static void Remove(Node *) { std::abort(); }
static void FreeMem(void *, size_t) { std::abort(); }
static void FreeSignal(int) {}
static void m68k_blitter_task_drop(M68KEmuContext *, Task *) {}
static void m68k_chipset_irq_task_drop(M68KEmuContext *, Task *) {}
static void m68k_devices_task_end(M68KEmuContext *, Task *, MsgPort *) {}
static void m68k_input_task_end(M68KEmuContext *) {}
static void m68k_ts_timers_free(M68KTaskState *) {}
static void m68k_socket_task_end(M68KEmuContext *, M68KTaskState *) {}
static void M68KEmu_FreeNestCpus(M68KEmuContext *, M68KTaskState *) {}
static void m68k_home_done(M68KEmuContext *, BPTR) {}
static M68KTaskState *m68k_ts_find(M68KEmuContext *context, Task *task)
{
    for (auto &state : context->tasks)
        if (state.task == task)
            return &state;
    return nullptr;
}

static void M68KEmu_DestroyContext(M68KEmuContext *context)
{
    check(!context->num_children && !context->gil.owner && !shadow_lookup(context, TASK) &&
          !live_allocs, "the last release follows child teardown and drops the task mapping");
    ++destroys;
}
static void m68k_chipset_wake_waiters(M68KEmuContext *) {}
#include "lifetime.inc"

static void m68k_gil_obtain(M68KEmuContext *context)
{
    assert(!context->gil.owner && !lock_depth);
    context->gil.owner = current;
    ++lock_depth;
    if (current == &worker.pr_Task)
        context->tasks[1].task = current;
    gil_switch_task(context);
}

static void m68k_gil_release(M68KEmuContext *context)
{
    assert(context->gil.owner == current && lock_depth == 1);
    if (current == &worker.pr_Task)
    {
        check(!m68k_ts_find(context, current) &&
              !m68k_read32(context, context->m68k_sysbase + M68K_EXECBASE_THISTASK),
              "the task state and ExecBase ThisTask are cleared before unlock");
        check(!shadow_lookup(context, TASK), "the task mapping is removed before unlock");
        ++drops;
    }
    context->gil.owner = nullptr;
    --lock_depth;
}

static void m68k_gil_yield(M68KEmuContext *) {}
static LONG SetIoErr(LONG) { return 0; }
static BPTR SelectOutput(BPTR stream)
{
    BPTR previous = worker.pr_COS;
    worker.pr_COS = stream;
    return previous;
}
static ULONG m68k_fh_stream(M68KEmuContext *, BPTR bptr) { return static_cast<ULONG>(bptr); }
static BPTR m68k_fh_in(M68KEmuContext *, ULONG addr, const char *) { return addr; }
static ULONG m68k_lock_current_unchanged(M68KEmuContext *, BPTR lock) { return static_cast<ULONG>(lock); }

static Process *CreateNewProc(const TagItem *tags)
{
    ++creates;
    assert(lock_depth == 1 && current == &parent.pr_Task && ctx.alive == 2 && ctx.num_children == 1);
    if (fail_create)
        return nullptr;
    worker.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    for (; tags->ti_Tag != TAG_DONE; ++tags)
        switch (tags->ti_Tag)
        {
            case NP_Entry: native_entry = reinterpret_cast<LONG (*)()>(tags->ti_Data); break;
            case NP_Name: worker.pr_Task.tc_Node.ln_Name = reinterpret_cast<const char *>(tags->ti_Data); break;
            case NP_UserData: worker.pr_Task.tc_UserData = reinterpret_cast<void *>(tags->ti_Data); break;
            case NP_Priority: worker.pr_Task.tc_Node.ln_Pri = static_cast<BYTE>(tags->ti_Data); break;
            default: break;
        }
    assert(native_entry && worker.pr_Task.tc_UserData && worker.pr_Task.tc_Node.ln_Name);
    return &worker;
}

static BYTE SetTaskPri(Task *task, LONG priority)
{
    assert(task == &worker.pr_Task);
    ++priority_calls;
    BYTE old = task->tc_Node.ln_Pri;
    task->tc_Node.ln_Pri = static_cast<BYTE>(priority);
    return old;
}

static void Signal(Task *task, ULONG mask)
{
    signal_task = task;
    signal_mask = mask;
}

enum class Model { M68LC040 };

class AROSMoira
{
public:
    M68KEmuContext *ctx;
    M68KTaskState *ts;
    ULONG pc = 0, d[8] = {}, a[8] = {};
    bool nested = false, nested_done = false, nested_returned = false, eng_hold = false;

    explicit AROSMoira(M68KEmuContext *context) : ctx(context), ts(m68k_ts_find(context, current)) {}
    void setModel(Model) {}
    void reset() {}
    void setSR(UWORD) {}
    void setD(int n, ULONG val) { d[n] = val; }
    void setA(int n, ULONG val) { a[n] = val; }
    ULONG getD(int n) { return d[n]; }
    ULONG getA(int n) { return a[n]; }
    ULONG getPC0() { return pc; }
    void setPC0(ULONG addr) { pc = addr; }
    void setPC(ULONG) {}
    void setIRD(UWORD) {}
    void setIRC(UWORD) {}
    bool engFPU() const { return false; }
    bool engAttachFPU() { return true; }
    void engYieldWaiters() {}
    bool pollChipsetIRQ(bool) { return false; }
    ULONG runGuestInstructions(bool) { execute(); return 1; }
    bool engSlice(bool, ULONG &) { std::abort(); }
    void execute();
};

static ULONG M68KEmu_GetA(void *cpu, int n) { return static_cast<AROSMoira *>(cpu)->getA(n); }
#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_D(n) (static_cast<AROSMoira *>(cpu)->getD(n))
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

static void m68k_process_port(struct M68KEmuContext *, ULONG, struct Task *) {}
static void m68k_process_windowptr(struct M68KEmuContext *, ULONG, struct Process *) {}

#include "lookup.inc"
#include "cpu.inc"
#include "task.inc"
#include "thunks.inc"

static void check_task_bytes()
{
    check(arena[TASK + M68K_TASK_TYPE] == NT_TASK &&
          m68k_read32(&ctx, TASK + M68K_TASK_NAME) == NAME &&
          m68k_read32(&ctx, TASK + M68K_TC_USERDATA) == PAYLOAD,
          "the 68k Task keeps its type, name, and own tc_UserData");
    check(m68k_read32(&ctx, TASK + M68K_TC_SPLOWER) == LOWER &&
          m68k_read32(&ctx, TASK + M68K_TC_SPUPPER) == UPPER &&
          m68k_read32(&ctx, TASK + M68K_TC_SPREG) == SP,
          "the Task keeps the stack fields supplied by the program");
    for (ULONG p = TASK + M68K_SIZEOF_TASK; p < TASK + M68K_SIZEOF_PROCESS; ++p)
        if (arena[p] != 0x5a)
        {
            check(false, "canary beyond the 92-byte Task");
            return;
        }
    check(true, "canary beyond the 92-byte Task");
}

static void check_trap_allocation(AROSMoira &cpu)
{
    constexpr ULONG first_trap = 14;
    cpu.setD(0, UINT32_MAX);
    const ULONG trap = static_cast<ULONG>(dispatch_exec_lvo(&ctx, &cpu, 342));
    check(trap == first_trap && m68k_read16(&ctx, TASK + M68K_TC_TRAPALLOC) ==
          (M68K_DEFAULT_TRAPALLOC | (1u << first_trap)),
          "AllocTrap(-1) takes trap 14 in the running Task's mask");
    cpu.setD(0, trap);
    dispatch_exec_lvo(&ctx, &cpu, 348);
    check(m68k_read16(&ctx, TASK + M68K_TC_TRAPALLOC) == M68K_DEFAULT_TRAPALLOC,
          "FreeTrap restores the running Task's initial mask");
}

void AROSMoira::execute()
{
    assert(nested && current == &worker.pr_Task && ctx->gil.owner == current);
    if (pc == ENTRY)
    {
        ++entries;
        check(getA(7) == SP - 4 && getA(7) >= LOWER && getA(7) < UPPER &&
              m68k_read32(ctx, SP) == PAYLOAD, "A7 uses the caller's exact stack and leaves arguments intact");
        bool zeroed = true;
        for (int i = 0; i < 8; ++i)
            zeroed &= !getD(i);
        for (int i = 0; i < 6; ++i)
            zeroed &= !getA(i);
        check(zeroed && getA(6) == ctx->m68k_sysbase, "entry registers and A6 SysBase");
        check(thunk_exec_FindTask(ctx, this) == TASK &&
              m68k_read32(ctx, ctx->m68k_sysbase + M68K_EXECBASE_THISTASK) == TASK,
              "FindTask(NULL) and ExecBase ThisTask use the same 68k Task");
        check_trap_allocation(*this);
        check_task_bytes();
        check(arena[TASK + M68K_TASK_PRI] == static_cast<UBYTE>(6), "FindTask keeps the updated priority");
        setD(1, 0);
        thunk_dos_SetArgStr_m(ctx, this);
        thunk_dos_SelectOutput_m(ctx, this);
        m68k_process_curdir(ctx, TASK, current);
        m68k_process_curdir_selected(ctx, current, 0x1234);
        check(m68k_dos_Cli(ctx, this) == 0, "Cli ignores the native wrapper");
        check_task_bytes();
        if (remove_self)
        {
            thunk_exec_RemTask_m(ctx, this);
            check(nested_done && !nested_returned, "RemTask(NULL) stops the entry");
            return;
        }
        if (fault_entry)
        {
            setPC0(ctx->mem_size);
            return;
        }
        setD(0, PAYLOAD);
    }
    else
    {
        assert(pc == FINAL);
        ++finals;
        check(getA(7) == SP - 4 && getD(0) == PAYLOAD &&
              thunk_exec_FindTask(ctx, this) == TASK, "finalPC continues on the same CPU and stack");
    }
    // A recorded RTS. The real CPU sets these flags on fetching the sentinel.
    assert(m68k_read32(ctx, getA(7)) == NEST_SENTINEL);
    setA(7, getA(7) + 4);
    nested_done = nested_returned = true;
}

static void reset()
{
    assert(!live_allocs);
    ctx = {};
    base = {};
    parent = worker = {};
    std::memset(arena, 0, sizeof(arena));
    ctx.mem = arena;
    ctx.mem_size = sizeof(arena);
    ctx.m68k_sysbase = 0x500;
    m68k_write32(&ctx, ctx.m68k_sysbase + M68K_EXECBASE_TASKTRAPCODE, M68KEMU_FAULT_STUB);
    m68k_write16(&ctx, ctx.m68k_sysbase + M68K_EXECBASE_TASKTRAPALLOC, M68K_DEFAULT_TRAPALLOC);
    ctx.emuBase = &base;
    ctx.low_guard = TRUE;
    ctx.running = TRUE;
    ctx.alive = base.lib.lib_OpenCnt = 1;
    current = ctx.emu_task = ctx.tasks[0].task = &parent.pr_Task;
    ctx.m68k_proc = 0x800;
    parent.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    ctx.tasks[1].semsig = -1;
    ctx.tasks[0].semsig = -1;
    shadow_register(&ctx, ctx.m68k_proc, current, task_layout.shadow_type);
    m68k_gil_obtain(&ctx);
    allocs = creates = guest_allocs = guest_frees = destroys = entries = finals = drops = priority_calls = 0;
    fail_alloc = fail_create = remove_self = fault_entry = FALSE;
    native_entry = nullptr;
    signal_task = nullptr;
    signal_mask = 0;
    mock_alloc_count = 0;
    poison_frees = free_saw_shadow_live = free_saw_ts_live = false;

    arena[TASK + M68K_TASK_TYPE] = NT_TASK;
    arena[TASK + M68K_TASK_PRI] = static_cast<UBYTE>(PRI);
    m68k_write32(&ctx, TASK + M68K_TASK_NAME, NAME);
    std::memcpy(arena + NAME, name, sizeof(name));
    m68k_write32(&ctx, TASK + M68K_TC_SPREG, SP);
    m68k_write32(&ctx, TASK + M68K_TC_SPLOWER, LOWER);
    m68k_write32(&ctx, TASK + M68K_TC_SPUPPER, UPPER);
    m68k_write32(&ctx, TASK + M68K_TC_USERDATA, PAYLOAD);
    m68k_write32(&ctx, SP, PAYLOAD);
    std::memset(arena + TASK + M68K_SIZEOF_TASK, 0x5a, M68K_SIZEOF_PROCESS - M68K_SIZEOF_TASK);

    // One AllocEntry-style MemList for the Task and stack.
    m68k_write32(&ctx, MEMENTRY, MEMLIST);
    m68k_write32(&ctx, MEMENTRY + 8, MEMLIST);
    m68k_write32(&ctx, MEMLIST, MEMENTRY + 4);
    m68k_write32(&ctx, MEMLIST + 4, MEMENTRY);
    arena[MEMLIST + 15] = 2;
    m68k_write32(&ctx, MEMLIST + 16, TASK);
    m68k_write32(&ctx, MEMLIST + 20, M68K_SIZEOF_TASK);
    m68k_write32(&ctx, MEMLIST + 24, LOWER);
    m68k_write32(&ctx, MEMLIST + 28, UPPER - LOWER);
}

static IPTR addtask(AROSMoira &cpu, ULONG task, ULONG entry, ULONG final)
{
    cpu.setA(1, task);
    cpu.setA(2, entry);
    cpu.setA(3, final);
    return dispatch_exec_lvo(&ctx, &cpu, 282);
}

static BYTE setpri(AROSMoira &cpu)
{
    cpu.setA(1, TASK);
    cpu.setD(0, 6);
    return static_cast<BYTE>(dispatch_exec_lvo(&ctx, &cpu, 300));
}

static void send_signal(AROSMoira &cpu, ULONG target = TASK, ULONG mask = SIGNAL)
{
    cpu.setA(1, target);
    cpu.setD(0, mask);
    dispatch_exec_lvo(&ctx, &cpu, 324);
}

static void check_trap_defaults(ULONG trap_code)
{
    if (trap_code)
        check(m68k_read32(&ctx, TASK + M68K_TC_TRAPCODE) == trap_code &&
              m68k_read32(&ctx, TASK + M68K_TC_TRAPDATA) == PAYLOAD &&
              m68k_read16(&ctx, TASK + M68K_TC_TRAPALLOC) == M68K_DEFAULT_TRAPALLOC &&
              m68k_read16(&ctx, TASK + M68K_TC_TRAPABLE) == 0,
              "AddTask preserves the supplied handler and data and resets stale trap masks");
    else
        check(m68k_read32(&ctx, TASK + M68K_TC_TRAPCODE) == M68KEMU_FAULT_STUB &&
              m68k_read16(&ctx, TASK + M68K_TC_TRAPALLOC) == M68K_DEFAULT_TRAPALLOC,
              "AddTask installs the fault stub and default allocation mask in a cleared Task");
}

static void run_case(ULONG final, BOOL remove, BOOL fault, BOOL parent_exits, ULONG trap_code = 0)
{
    reset();
    AROSMoira cpu(&ctx);
    remove_self = remove;
    fault_entry = fault;
    if (trap_code)
    {
        m68k_write32(&ctx, TASK + M68K_TC_TRAPCODE, trap_code);
        m68k_write32(&ctx, TASK + M68K_TC_TRAPDATA, PAYLOAD);
        m68k_write16(&ctx, TASK + M68K_TC_TRAPALLOC, 1u << 3);
        m68k_write16(&ctx, TASK + M68K_TC_TRAPABLE, 1u << 4);
    }
    IPTR result = addtask(cpu, TASK, ENTRY, final);
    check(result == TASK, "AddTask returns the original A1 in D0");
    check(creates == 1 && native_entry && ctx.num_children == 1 && ctx.alive == 2 && !entries,
          "the child is counted and held before it runs 68k code");
    // The remaining checks need the child and its recorded native entry.
    if (result != TASK || !native_entry)
    {
        m68k_gil_release(&ctx);
        return;
    }
    check_trap_defaults(trap_code);
    check(shadow_lookup(&ctx, TASK) == &worker.pr_Task && worker.pr_Task.tc_Node.ln_Pri == PRI &&
          arena[TASK + M68K_TASK_PRI] == static_cast<UBYTE>(PRI), "A1 maps to the native task at the supplied priority");
    check_task_bytes();
    cpu.setA(1, NAME);
    check(thunk_exec_FindTask(&ctx, &cpu) == TASK, "FindTask(name) returns A1 from the parent");
    check(EXEC_SIGNAL_MANUAL_ENTRIES == 1, "Exec table has exactly one -324 Signal() entry");
    send_signal(cpu, TASK, SIGNAL | SIGF_M68KEMU);
    check(signal_task == &worker.pr_Task && signal_mask == SIGNAL,
          "dispatched Signal(A1, mask) reaches the native child and masks SIGF_M68KEMU");
    static Task native_handle_task = {};
    static void *handle_slots[1] = { &native_handle_task };
    ctx.handles = handle_slots;
    ctx.num_handles = 1;
    signal_task = nullptr;
    signal_mask = 0;
    send_signal(cpu, M68KEMU_HANDLE_BASE, SIGNAL | SIGF_M68KEMU);
    check(signal_task == &native_handle_task && signal_mask == SIGNAL,
          "dispatched Signal(handle, mask) reaches the native handle and masks SIGF_M68KEMU");
    ctx.handles = nullptr;
    ctx.num_handles = 0;
    check(setpri(cpu) == PRI && priority_calls == 1 && worker.pr_Task.tc_Node.ln_Pri == 6,
          "SetTaskPri(A1) reaches the native child and returns the old priority");
    check(addtask(cpu, TASK, ENTRY, final) == 0 && creates == 1, "a live Task cannot be added twice");

    m68k_gil_release(&ctx);
    if (parent_exits)
    {
        m68k_context_release(&ctx);
        check(ctx.alive == 1 && !destroys, "the child hold lets the parent exit first");
    }
    current = &worker.pr_Task;
    native_entry();
    current = &parent.pr_Task;
    check(entries == 1 && finals == static_cast<unsigned>(final && !remove && !fault),
          "finalPC only runs after a normal return, and may be absent");
    check(ctx.faulted == fault && ctx.running == !fault, "the child uses the existing fault policy");
    check(!ctx.num_children && !live_allocs && drops == 1 && ctx.alive == !parent_exits &&
          destroys == static_cast<unsigned>(parent_exits) && base.lib.lib_OpenCnt == ctx.alive,
          "child departure balances the count, context hold and native allocation");
    check(!guest_allocs && !guest_frees && m68k_read32(&ctx, MEMENTRY) == MEMLIST &&
          m68k_read32(&ctx, MEMLIST + 16) == TASK && m68k_read32(&ctx, MEMLIST + 24) == LOWER,
          "without exact heap records, tc_MemEntry allocations stay in place");
    check_task_bytes();
    if (!parent_exits)
    {
        cpu.setA(1, NAME);
        check(thunk_exec_FindTask(&ctx, &cpu) == 0, "the 68k name stops resolving when the task departs");
        signal_task = nullptr;
        send_signal(cpu);
        check(!signal_task && setpri(cpu) == 0 && priority_calls == 1,
              "signals and priority changes through a departed 68k Task reach no native task");
        int reused_port = 0;
        check(shadow_register(&ctx, TASK, &reused_port, port_layout.shadow_type) == TASK,
              "another shadow type can reuse the departed Task address");
        signal_task = nullptr;
        send_signal(cpu);
        check(!signal_task && setpri(cpu) == 0 && priority_calls == 1,
              "Signal and SetTaskPri refuse a non-Task shadow reusing the departed Task address");
        shadow_remove(&ctx, TASK);
    }
    native_entry = nullptr;
}

static void rejects()
{
    reset();
    AROSMoira cpu(&ctx);
    check(!addtask(cpu, 0, ENTRY, 0) && !addtask(cpu, TASK + 1, ENTRY, 0) &&
          !addtask(cpu, ctx.mem_size - 10, ENTRY, 0), "null, odd and truncated Task addresses are rejected");
    check(!addtask(cpu, TASK, 0, 0) && !addtask(cpu, TASK, ENTRY + 1, 0) &&
          !addtask(cpu, TASK, ctx.mem_size, 0) && !addtask(cpu, TASK, ENTRY, ctx.mem_size),
          "invalid entry and final addresses are rejected");
    m68k_write32(&ctx, TASK + M68K_TC_SPLOWER, UPPER);
    last_log[0] = '\0';
    check(!addtask(cpu, TASK, ENTRY, 0) && std::strstr(last_log, "tc_SPLower/tc_SPUpper"),
          "equal stack bounds are rejected with field diagnostic");
    m68k_write32(&ctx, TASK + M68K_TC_SPLOWER, TASK);
    m68k_write32(&ctx, TASK + M68K_TC_SPREG, TASK + 8);
    last_log[0] = '\0';
    check(!addtask(cpu, TASK, ENTRY, 0) && std::strstr(last_log, "overlaps Task"),
          "a stack overlapping its Task block is rejected with overlap diagnostic");
    m68k_write32(&ctx, TASK + M68K_TC_SPLOWER, 0);
    last_log[0] = '\0';
    check(!addtask(cpu, TASK, ENTRY, 0) && std::strstr(last_log, "tc_SPLower/tc_SPUpper"),
          "a null lower bound is rejected with field diagnostic");
    m68k_write32(&ctx, TASK + M68K_TC_SPLOWER, LOWER);
    m68k_write32(&ctx, TASK + M68K_TC_SPUPPER, ctx.mem_size + 1);
    last_log[0] = '\0';
    check(!addtask(cpu, TASK, ENTRY, 0) && std::strstr(last_log, "tc_SPLower/tc_SPUpper"),
          "an upper bound outside 68k memory is rejected with field diagnostic");
    m68k_write32(&ctx, TASK + M68K_TC_SPUPPER, UPPER);
    const ULONG invalid_sp[] = {0, LOWER + 2, SP + 1, UPPER + 2, UINT32_MAX};
    for (ULONG sp : invalid_sp)
    {
        m68k_write32(&ctx, TASK + M68K_TC_SPREG, sp);
        last_log[0] = '\0';
        check(!addtask(cpu, TASK, ENTRY, 0) && std::strstr(last_log, "tc_SPReg"),
              "an invalid SP or short return frame is rejected with tc_SPReg diagnostic");
    }
    m68k_write32(&ctx, TASK + M68K_TC_SPREG, SP);
    arena[TASK + M68K_TASK_TYPE] = NT_PROCESS;
    check(!addtask(cpu, TASK, ENTRY, 0), "NT_PROCESS is still rejected by AddTask");
    arena[TASK + M68K_TASK_TYPE] = 99;
    check(!addtask(cpu, TASK, ENTRY, 0), "unknown ln_Type is rejected by AddTask");
    arena[TASK + M68K_TASK_TYPE] = NT_TASK;
    m68k_write32(&ctx, TASK + M68K_TASK_NAME, ctx.mem_size - 1);
    arena[ctx.mem_size - 1] = 'x';
    check(!addtask(cpu, TASK, ENTRY, 0), "an unterminated name is rejected");
    check(!allocs && !creates && !ctx.num_children && ctx.alive == 1 && !shadow_lookup(&ctx, TASK),
          "invalid inputs leave the native process, child count, context and registry untouched");
    m68k_write32(&ctx, TASK + M68K_TASK_NAME, NAME);
    fail_alloc = TRUE;
    check(!addtask(cpu, TASK, ENTRY, 0) && !creates && !live_allocs,
          "a native allocation failure starts nothing");
    fail_alloc = FALSE;
    fail_create = TRUE;
    check(!addtask(cpu, TASK, ENTRY, 0) && !native_entry && !live_allocs &&
          !ctx.num_children && ctx.alive == 1 && !shadow_lookup(&ctx, TASK),
          "a native creation failure rolls back the count, hold and allocation");
    unsigned before = creates;
    ctx.num_shadows = M68KEMU_MAX_SHADOWS;
    check(!addtask(cpu, TASK, ENTRY, 0) && creates == before && !live_allocs,
          "a full registry prevents native creation");
    m68k_gil_release(&ctx);
}

static void cleared_type_and_remote_remtask()
{
    reset();
    AROSMoira cpu(&ctx);
    /* R1: cleared ln_Type (0) is accepted and normalized to NT_TASK. */
    arena[TASK + M68K_TASK_TYPE] = 0;
    IPTR result = addtask(cpu, TASK, ENTRY, 0);
    check(result == TASK && arena[TASK + M68K_TASK_TYPE] == NT_TASK,
          "R1: AddTask accepts ln_Type 0 and writes NT_TASK into the 68k Task");
    if (result != TASK || !native_entry)
    {
        m68k_gil_release(&ctx);
        return;
    }
    /* Refusing remote removal faults the program even before the runner starts. */
    last_log[0] = '\0';
    cpu.setA(1, TASK);
    dispatch_exec_lvo(&ctx, &cpu, 288);
    check(ctx.faulted && !ctx.running && std::strstr(last_log, "program fault: RemTask of another AddTask task is not supported"),
          "RemTask(other) reports the unsupported AddTask operation and faults the program");
    m68k_gil_release(&ctx);
    current = &worker.pr_Task;
    native_entry();
    current = &parent.pr_Task;
    check(entries == 0 && !ctx.num_children && !live_allocs,
          "the registered runner exits without executing after the fault");
    native_entry = nullptr;
}

static bool freed_bytes_intact(ULONG addr, ULONG size)
{
    for (ULONG i = 0; i < size; ++i)
        if (arena[addr + i] != FREED)
            return false;
    return true;
}

static void mementry_teardown_order_checks()
{
    /* Valid live CreateTask-style tc_MemEntry: Task, stack, and MemList must
       all be freed ONLY after task state and shadow mapping are gone, and
       peer Signal() to the freed (and reused) address must remain refused. */
    reset();
    AROSMoira cpu(&ctx);
    mock_heap_add(MEMLIST, 32);
    mock_heap_add(TASK, M68K_SIZEOF_TASK);
    mock_heap_add(LOWER, UPPER - LOWER);
    poison_frees = true;

    IPTR result = addtask(cpu, TASK, ENTRY, 0);
    check(result == TASK && native_entry, "mementry: AddTask succeeded for tracked CreateTask layout");
    if (result != TASK || !native_entry)
    {
        m68k_gil_release(&ctx);
        return;
    }
    setpri(cpu);
    m68k_gil_release(&ctx);
    current = &worker.pr_Task;
    native_entry();
    current = &parent.pr_Task;

    check(guest_frees == 3 && !free_saw_shadow_live && !free_saw_ts_live &&
          freed_bytes_intact(TASK, M68K_SIZEOF_TASK) &&
          freed_bytes_intact(LOWER, UPPER - LOWER) &&
          freed_bytes_intact(MEMLIST, 32),
          "mementry: Task, stack, and MemList freed only after shadow and task state were dropped");
    signal_task = nullptr;
    send_signal(cpu);
    check(!signal_task && setpri(cpu) == 0,
          "mementry: peer Signal() and SetTaskPri() refuse freed Task address");
    int reused_port = 0;
    check(shadow_register(&ctx, TASK, &reused_port, port_layout.shadow_type) == TASK,
          "mementry: non-Task shadow can reuse freed Task address");
    signal_task = nullptr;
    send_signal(cpu);
    check(!signal_task && setpri(cpu) == 0,
          "mementry: peer Signal() refuses MsgPort shadow reusing freed Task address");
    shadow_remove(&ctx, TASK);
    native_entry = nullptr;

    /* Forged ml_NumEntries on a real heap MemList must free nothing. */
    reset();
    mock_heap_add(MEMLIST, 32);
    mock_heap_add(TASK, M68K_SIZEOF_TASK);
    mock_heap_add(LOWER, UPPER - LOWER);
    arena[MEMLIST + 15] = 50;
    poison_frees = true;
    result = addtask(cpu, TASK, ENTRY, 0);
    check(result == TASK && native_entry, "mementry: forged-count task started");
    if (result != TASK || !native_entry)
    {
        m68k_gil_release(&ctx);
        return;
    }
    setpri(cpu);
    m68k_gil_release(&ctx);
    current = &worker.pr_Task;
    native_entry();
    current = &parent.pr_Task;
    check(guest_frees == 0 && M68KEmu_HeapIsExact(&ctx, TASK, M68K_SIZEOF_TASK) &&
          M68KEmu_HeapIsExact(&ctx, LOWER, UPPER - LOWER) &&
          M68KEmu_HeapIsExact(&ctx, MEMLIST, 32),
          "mementry: forged ml_NumEntries frees zero blocks");
    native_entry = nullptr;
}

int main()
{
    run_case(0, FALSE, FALSE, FALSE);
    run_case(FINAL, FALSE, FALSE, TRUE, TRAP_HANDLER);
    run_case(FINAL, TRUE, FALSE, FALSE);
    run_case(FINAL, FALSE, TRUE, FALSE);
    rejects();
    cleared_type_and_remote_remtask();
    mementry_teardown_order_checks();
    std::printf("Exec AddTask: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
