/* Copyright (C) 2026, The AROS Development Team. All rights reserved.
   The actual production code for the parts of the program's ExecBase that
   exec keeps per CPU, for its scheduler alone, or behind its own locks,
   over a recording, standalone C fixture: the five empty lists and the
   scheduler fields, IDNestCnt and TDNestCnt, and FindName() on those
   lists. No AROS SDK, application, CPU core or C++ runtime is required. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
#define TRUE 1
#define FALSE 0
#define SIGF_SINGLE (1u << 4)

#include "constants.inc"
#include "gil_type.inc"

struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct MsgPort { struct Node mp_Node; };
struct M68KTaskState { LONG forbid, disable; };
struct Task { ULONG signals; struct M68KTaskState state; };
struct M68KEngWaiter;
#if !HAVE_GIL_WAIT_QUEUE
struct SignalSemaphore { struct Task *ss_Owner; };
#endif
struct M68KStructLayout { UWORD shadow_type; };
struct M68KEmuContext
{
    UBYTE *mem; ULONG mem_size; BOOL low_guard;
    LONG forbid, disable;
    ULONG m68k_sysbase;
    BOOL eng_active, eng_yield_needed, faulted;
    struct Task *eng_caller;
    struct M68KEngWaiter *eng_waiters;
#if HAVE_GIL_WAIT_QUEUE
    struct M68KGil gil;
#else
    struct SignalSemaphore gil;
#endif
    ULONG pubports[16];     /* the program's AddPort()ed ports: none here */
    struct { ULONG base; } *m68klibs; /* no guest libraries in this fixture */
    UWORD num_m68klibs;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; UBYTE exec_task; } shadow_map[1];
};
struct TestCPU { ULONG d[8], a[8]; };
#define THUNK_A(n) (((struct TestCPU *)cpu)->a[n])
#define THUNK_D(n) (((struct TestCPU *)cpu)->d[n])
#define THUNK_PTR(n) test_native(ctx, THUNK_A(n))

#define ARENA 8192u
#define BASE 2048u              /* the program's ExecBase */
#define EXECBASE_SIZE 632u
#define NAMES 4096u
static UBYTE arena[ARENA], saved[ARENA];
static struct M68KEmuContext context;
static unsigned checks, failures, dropped;
static void check(int ok, const char *label)
{
    ++checks;
    if (!ok) { if (failures < 40) printf("FAIL: %s\n", label); ++failures; }
}
static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{ (void)ctx; (void)addr; (void)who; ++dropped; }
#include "accessors.inc"

static const UWORD private_lists[5] = { M68K_EXECBASE_INTRLIST, M68K_EXECBASE_PORTLIST,
    M68K_EXECBASE_TASKREADY, M68K_EXECBASE_TASKWAIT, M68K_EXECBASE_SEMAPHORELIST };
static const UBYTE private_types[5] = { NT_INTERRUPT, NT_MSGPORT, NT_TASK, NT_TASK, NT_SEMAPHORE };

/* What the bridge and exec would do, recorded. */
static struct List native_lists[5];        /* stand for the native ExecBase lists */
static BOOL lists_mapped;                  /* registered as shadows, as a tree that maps them does */
static unsigned lookups_of_private, native_findname, findport_calls, findsem_calls, shadows_made, native_pointers;
static const char *findport_name, *shadow_struct;
static void *shadow_native;
static struct MsgPort the_port;
static struct MsgPort *findport_result;
static IPTR findsem_result;

static struct Task owner_task, waiting_task;

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout task = { .shadow_type = 1 };
    return !strcmp(name, "Task") ? &task : NULL;
}

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    if (addr == 1)
        return &waiting_task;
    for (int i = 0; i < 5; i++)
        if (addr == BASE + private_lists[i])
        {
            ++lookups_of_private;
            return lists_mapped ? &native_lists[i] : NULL;
        }
    return NULL;
}
static void *test_native(struct M68KEmuContext *ctx, ULONG addr)
{
    void *shadow = shadow_lookup(ctx, addr);
    ++native_pointers;
    return shadow ? shadow : m68k_to_host(ctx, addr);
}
static struct Node *FindName(struct List *list, CONST_STRPTR name)
{ (void)list; (void)name; ++native_findname; return NULL; }
static struct MsgPort *FindPort(CONST_STRPTR name)
{ ++findport_calls; findport_name = name; return findport_result; }
static IPTR thunk_exec_FindSemaphore(struct M68KEmuContext *ctx, void *cpu)
{ (void)ctx; (void)cpu; ++findsem_calls; return findsem_result; }
static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *struct_name, void *native)
{ (void)ctx; ++shadows_made; shadow_struct = struct_name; shadow_native = native; return 0x00123456u; }
static ULONG openlibrary_calls;
static ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *ctx, const char *name)
{ (void)ctx; (void)name; ++openlibrary_calls; return 0x00ABCDEFu; }
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{ (void)ctx; (void)name; return 0; }
static struct Task owner_task, waiting_task;
static struct Task *current;
static unsigned forbid_depth, wait_steps;
static BOOL schedule_owner, handover;

static struct Task *FindTask(CONST_STRPTR name) { (void)name; return current; }
static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; return &task->state; }
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx) { return m68k_ts_find(ctx, current); }
static void Forbid(void) { ++forbid_depth; }
static void Permit(void) { assert(forbid_depth); --forbid_depth; }
static void Signal(struct Task *task, ULONG mask) { task->signals |= mask; }
static ULONG SetSignal(ULONG signals, ULONG mask)
{
    ULONG old = current->signals;
    current->signals = (old & ~mask) | (signals & mask);
    return old;
}
static void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{ (void)ctx; assert(addr == 1); return &waiting_task; }
static ULONG Wait(ULONG mask);

#if !HAVE_GIL_WAIT_QUEUE
static void InitSemaphore(struct SignalSemaphore *sem) { sem->ss_Owner = NULL; }
static void ObtainSemaphore(struct SignalSemaphore *sem)
{
    if (sem->ss_Owner && sem->ss_Owner != current)
        Wait(SIGF_SINGLE);       /* UP Exec can return before the handover */
    else
        sem->ss_Owner = current;
}
static void ReleaseSemaphore(struct SignalSemaphore *sem) { sem->ss_Owner = NULL; }
#endif

/* This fixture exercises nesting. The handoff has its own fixture. */
static void gil_switch_task(struct M68KEmuContext *ctx) { (void)ctx; }

#if HAVE_EXECBASE_PRIVATE
#include "private.inc"
#else
/* A tree that maps the lists: setting up the ExecBase registers the five
   lists as shadows of the native ones and writes nothing of the kind into
   the program's memory, and no call keeps the nesting counts. */
static void m68k_execbase_private(struct M68KEmuContext *ctx, ULONG base)
{ (void)ctx; (void)base; lists_mapped = TRUE; }
static void m68k_nest_counts(struct M68KEmuContext *ctx) { (void)ctx; }
#endif
#if HAVE_ENG_WAIT_IDLE
BOOL m68k_eng_wait_idle(struct M68KEmuContext *ctx);
#endif
/* the thunks take the CPU state whether they read it or not */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "thunks.inc"
#pragma GCC diagnostic pop
static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return FALSE;
}

static void m68k_exec_wait_progress(struct M68KEmuContext *ctx, struct Task *task, BOOL bridge)
{
    (void)ctx;
    (void)task;
    (void)bridge;
}

#include "tasks.inc"

static void (*owner_release)(struct M68KEmuContext *) = m68k_gil_release;

static struct Task *gil_owner(void)
{
#if HAVE_GIL_WAIT_QUEUE
    return context.gil.owner;
#else
    return context.gil.ss_Owner;
#endif
}

/* Run the owner while its peer waits. The first handshaking signal comes
   from the guest. The next private wake models a timer reply, then the
   owner releases the lock on the following wait. */
static ULONG Wait(ULONG mask)
{
    assert(!forbid_depth);
    if (schedule_owner && current == &waiting_task && !(current->signals & mask) && !handover)
    {
        current = &owner_task;
        if (++wait_steps == 1)
        {
            struct TestCPU cpu = { .d = {SIGF_SINGLE}, .a = {[1] = 1} };

            thunk_exec_Signal(&context, &cpu);
            if (!(waiting_task.signals & mask))
                Signal(&waiting_task, SIGF_M68KEMU);
        }
        else
        {
            handover = TRUE;
            owner_release(&context);
        }
        current = &waiting_task;
    }
    ULONG received = current->signals & mask;
    current->signals &= ~mask;
    return received;
}

static void put32(ULONG at, ULONG v)
{
    assert((uint64_t)at + 4 <= ARENA);
    arena[at] = (UBYTE)(v >> 24); arena[at+1] = (UBYTE)(v >> 16); arena[at+2] = (UBYTE)(v >> 8); arena[at+3] = (UBYTE)v;
}
static ULONG get32(ULONG at)
{
    assert((uint64_t)at + 4 <= ARENA);
    return (ULONG)arena[at] << 24 | (ULONG)arena[at+1] << 16 | (ULONG)arena[at+2] << 8 | arena[at+3];
}
static UWORD get16(ULONG at) { return (UWORD)(arena[at] << 8 | arena[at+1]); }
/* s is a string literal: its size is known, terminator included */
#define name_at(at, s) (memcpy(arena + (at), (s), sizeof(s)), (ULONG)(at))
static void reset(void)
{
    memset(arena, 0xA5, sizeof(arena));
    memset(&context, 0, sizeof(context));
    context.mem = arena; context.mem_size = ARENA; context.m68k_sysbase = BASE;
    context.shadow_map[0].m68k_addr = 1;
    context.shadow_map[0].native_ptr = &waiting_task;
    context.shadow_map[0].type = 1;
    context.shadow_map[0].exec_task = 0;
    context.num_shadows = 1;
    memset(&owner_task, 0, sizeof(owner_task));
    memset(&waiting_task, 0, sizeof(waiting_task));
    current = &owner_task;
    forbid_depth = wait_steps = 0;
    schedule_owner = handover = FALSE;
    owner_release = m68k_gil_release;
    m68k_gil_init(&context);
    lists_mapped = FALSE; dropped = 0;
    lookups_of_private = native_findname = findport_calls = findsem_calls = shadows_made = native_pointers = 0;
    openlibrary_calls = 0;
    findport_name = shadow_struct = NULL; shadow_native = NULL; findport_result = NULL; findsem_result = 0;
}
/* the two counts are signed bytes */
static int nest_count(ULONG at) { int v = arena[at]; return v < 128 ? v : v - 256; }
static int id(void) { return nest_count(BASE + M68K_EXECBASE_IDNESTCNT); }
static int td(void) { return nest_count(BASE + M68K_EXECBASE_TDNESTCNT); }
static IPTR find_name(ULONG list, ULONG name)
{
    struct TestCPU cpu = {{0},{0}}; cpu.a[0] = list; cpu.a[1] = name;
    return thunk_exec_FindName(&context, &cpu);
}

/* The lists and the scheduler fields the program is given. */
static void layout(void)
{
    static const char *const names[5] = { "IntrList", "PortList", "TaskReady", "TaskWait", "SemaphoreList" };
    char label[96];
    unsigned i, at, before = checks, failed = failures;

    reset(); context.forbid = context.disable = 0;
    memcpy(saved, arena, ARENA);
    m68k_execbase_private(&context, BASE);
    for (i = 0; i < 5; i++)
    {
        ULONG l = BASE + private_lists[i];
        snprintf(label, sizeof(label), "%s: lh_Head is the tail node", names[i]);
        check(get32(l) == l + 4, label);
        snprintf(label, sizeof(label), "%s: lh_Tail is 0", names[i]);
        check(get32(l + 4) == 0, label);
        snprintf(label, sizeof(label), "%s: lh_TailPred is the head node, so the list is empty", names[i]);
        check(get32(l + 8) == l, label);
        snprintf(label, sizeof(label), "%s: its node type, and no padding left over", names[i]);
        check(arena[l + 12] == private_types[i] && arena[l + 13] == 0, label);
        snprintf(label, sizeof(label), "%s: not registered as a shadow of a native list", names[i]);
        check(shadow_lookup(&context, l) == NULL, label);
    }
    check(get32(BASE + M68K_EXECBASE_IDLECOUNT) == 0 && get32(BASE + M68K_EXECBASE_DISPCOUNT) == 0, "IdleCount and DispCount are the emulator's 0");
    check(get16(BASE + M68K_EXECBASE_QUANTUM) == 4 && get16(BASE + M68K_EXECBASE_ELAPSED) == 4, "Quantum and Elapsed are exec's time slice");
    check(get16(BASE + M68K_EXECBASE_SYSFLAGS) == 0 && get16(BASE + M68K_EXECBASE_ATTNRESCHED) == 0, "SysFlags and AttnResched are 0");
    check(id() == -1 && td() == -1, "IDNestCnt and TDNestCnt are -1 with no nesting");
    /* everything else in and around the ExecBase is as it was */
    for (at = 0; at < ARENA; at++)
    {
        BOOL mine = FALSE;
        for (i = 0; i < 5; i++)
            if (at >= BASE + private_lists[i] && at < BASE + private_lists[i] + 14u) mine = TRUE;
        if (at >= BASE + M68K_EXECBASE_IDLECOUNT && at < BASE + M68K_EXECBASE_ATTNFLAGS) mine = TRUE;
        if (at >= BASE + M68K_EXECBASE_ATTNRESCHED && at < BASE + M68K_EXECBASE_ATTNRESCHED + 2u) mine = TRUE;
        if (!mine && arena[at] != saved[at]) break;
    }
    check(at == ARENA, "nothing else is written: ThisTask, AttnFlags, the other lists, the rest of memory");
    check(!dropped, "no write was refused");
    printf("layout: %u checks, %u failed\n", checks - before, failures - failed);
}

/* IDNestCnt and TDNestCnt follow the program's own Disable() and Forbid(). */
static void nesting(void)
{
    static const struct { LONG forbid, disable; int id, td; } table[] =
    {
        { 0, 0, -1, -1 }, { 1, 0, -1, 0 }, { 3, 0, -1, 2 },
        { 1, 1, 0, -1 },        /* one Disable(): it counts as a Forbid() inside the emulator only */
        { 2, 1, 0, 0 }, { 3, 2, 1, 0 }, { 5, 2, 1, 2 },
        { 0, 1, 0, -1 },        /* a Permit() too many under Disable(): TDNestCnt does not go below -1 */
    };
    struct TestCPU cpu = {{0},{0}};
    char label[96];
    unsigned i, before = checks, failed = failures;

    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
    {
        reset(); m68k_execbase_private(&context, BASE);
        context.forbid = table[i].forbid; context.disable = table[i].disable;
        m68k_nest_counts(&context);
        snprintf(label, sizeof(label), "forbid %d, disable %d give IDNestCnt %d and TDNestCnt %d",
                 (int)table[i].forbid, (int)table[i].disable, table[i].id, table[i].td);
        check(id() == table[i].id && td() == table[i].td, label);
    }
    reset(); m68k_execbase_private(&context, BASE);
    thunk_exec_Forbid(&context, &cpu);     check(td() == 0 && id() == -1, "Forbid() raises TDNestCnt to 0");
    thunk_exec_Forbid(&context, &cpu);     check(td() == 1 && id() == -1, "a nested Forbid() raises it to 1");
    thunk_exec_Permit(&context, &cpu);     check(td() == 0, "Permit() lowers it");
    thunk_exec_Permit(&context, &cpu);     check(td() == -1, "the last Permit() gives -1");
    thunk_exec_Permit(&context, &cpu);     check(td() == -1 && id() == -1, "a Permit() too many changes nothing");
    thunk_exec_Disable_m(&context, &cpu);  check(id() == 0 && td() == -1, "Disable() raises IDNestCnt and leaves TDNestCnt");
    thunk_exec_Forbid(&context, &cpu);     check(id() == 0 && td() == 0, "Forbid() under Disable() shows in TDNestCnt");
    thunk_exec_Disable_m(&context, &cpu);  check(id() == 1 && td() == 0, "a nested Disable() raises IDNestCnt to 1");
    thunk_exec_Enable_m(&context, &cpu);   check(id() == 0 && td() == 0, "Enable() lowers it");
    thunk_exec_Enable_m(&context, &cpu);   check(id() == -1 && td() == 0, "the last Enable() gives -1, the Forbid() stays");
    thunk_exec_Enable_m(&context, &cpu);   check(id() == -1 && td() == 0, "an Enable() too many changes nothing");
    thunk_exec_Permit(&context, &cpu);     check(id() == -1 && td() == -1, "and the Permit() ends the nesting");
    /* a task of the program that takes the lock brings its own nesting */
    reset(); m68k_execbase_private(&context, BASE);
    owner_task.state.forbid = 2; owner_task.state.disable = 1;
    m68k_gil_obtain(&context);
    check(context.forbid == 2 && context.disable == 1 && !owner_task.state.forbid &&
          !owner_task.state.disable && gil_owner() == &owner_task,
          "the task that takes the lock gets its nesting back");
    check(id() == 0 && td() == 0, "and the ExecBase shows that task's nesting");
    m68k_gil_release(&context);
    current = &waiting_task;
    m68k_gil_obtain(&context);
    check(id() == -1 && td() == -1, "a task without nesting shows -1 again");
    m68k_gil_release(&context);
    /* no ExecBase yet, or no memory: nothing is written */
    reset(); memcpy(saved, arena, ARENA);
    context.m68k_sysbase = 0; context.forbid = 3;
    m68k_nest_counts(&context);
    check(!memcmp(saved, arena, ARENA), "without an ExecBase the counts are written nowhere");
    printf("nesting: %u checks, %u failed\n", checks - before, failures - failed);
}

static void dispatch_register_thunk(ULONG vector, struct TestCPU *cpu)
{
    static const struct {
        ULONG vector;
        IPTR (*thunk)(struct M68KEmuContext *, void *);
    } table[] = {
#include "register_thunks.inc"
    };

    for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++)
    {
        if (table[i].vector == vector)
        {
            /* The manual thunk dispatcher writes the call result into D0. */
            cpu->d[0] = (ULONG)table[i].thunk(&context, cpu);
            return;
        }
    }
    check(FALSE, "missing Exec vector");
}

static void register_preservation(void)
{
    static const struct { ULONG vector; const char *name; ULONG d0, d1; } cases[] =
    {
        { 132, "Forbid()",  0x12345678u, 0x5a5a51a1u },
        { 120, "Disable()", 0x87654321u, 0x5a5a51a2u },
        { 126, "Enable()",  0xffffffffu, 0x5a5a51a3u },
        { 138, "Permit()",  0x5bf96038u, 0x5a5a51a4u },
    };
    struct TestCPU cpu = { {0}, {0} };
    unsigned before = checks, failed = failures;

    reset();
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        char label[32];

        cpu.d[0] = cases[i].d0;
        cpu.d[1] = cases[i].d1;
        dispatch_register_thunk(cases[i].vector, &cpu);
        snprintf(label, sizeof(label), "%s preserves D0", cases[i].name);
        check(cpu.d[0] == cases[i].d0, label);
        snprintf(label, sizeof(label), "%s preserves D1", cases[i].name);
        check(cpu.d[1] == cases[i].d1, label);
    }
    printf("exec register preservation: %u checks, %u failed\n", checks - before, failures - failed);
}

/* FindName() on the lists: never the native list, the locking calls where there is one. */
static void lookup(void)
{
    ULONG rexx, absent, list, n1, n2;
    IPTR r;
    unsigned i, before = checks, failed = failures;

    reset(); m68k_execbase_private(&context, BASE);
    rexx = name_at(NAMES, "REXX");
    findport_result = &the_port;
    r = find_name(BASE + M68K_EXECBASE_PORTLIST, rexx);
    check(findport_calls == 1 && findport_name && !strcmp(findport_name, "REXX"), "PortList: the name goes to FindPort() once");
    check(shadows_made == 1 && shadow_struct && !strcmp(shadow_struct, "MsgPort") && shadow_native == &the_port,
          "PortList: the port found is given as a MsgPort shadow");
    check(r == 0x00123456u, "PortList: FindName() returns that shadow");
    check(!native_findname && !native_pointers, "PortList: the native list is neither walked nor handed to a native call");
    reset(); m68k_execbase_private(&context, BASE);
    absent = name_at(NAMES + 16, "no such port");
    r = find_name(BASE + M68K_EXECBASE_PORTLIST, absent);
    check(r == 0 && findport_calls == 1 && !shadows_made && !native_findname, "PortList: a name FindPort() does not know gives 0 and no shadow");
    r = find_name(BASE + M68K_EXECBASE_PORTLIST, 0);
    check(r == 0 && findport_calls == 1 && !native_findname, "PortList: no name gives 0 without a call");
    reset(); m68k_execbase_private(&context, BASE);
    rexx = name_at(NAMES, "REXX");
    findsem_result = 0x00777000u;
    r = find_name(BASE + M68K_EXECBASE_SEMAPHORELIST, rexx);
    check(findsem_calls == 1 && r == 0x00777000u, "SemaphoreList: the lookup is FindSemaphore()'s, with its result");
    check(!findport_calls && !native_findname && !native_pointers, "SemaphoreList: no other lookup and no native list");
    for (i = 0; i < 5; i++)
    {
        static const char *const labels[5] = {
            "IntrList: FindName() finds nothing and touches no native list",
            "PortList", "TaskReady: FindName() finds nothing and touches no native list",
            "TaskWait: FindName() finds nothing and touches no native list", "SemaphoreList" };
        if (i == 1 || i == 4) continue;
        reset(); m68k_execbase_private(&context, BASE);
        rexx = name_at(NAMES, "REXX");
        r = find_name(BASE + private_lists[i], rexx);
        check(r == 0 && !native_findname && !native_pointers && !findport_calls && !findsem_calls, labels[i]);
    }
    /* the lists that hold the program's own bases, and a list of its own, are as before */
    reset(); m68k_execbase_private(&context, BASE);
    rexx = name_at(NAMES, "REXX");
    r = find_name(BASE + M68K_EXECBASE_LIBLIST, rexx);
    check(r == 0x00ABCDEFu && openlibrary_calls == 1 && !native_findname, "LibList still opens the library for the program");
    check(find_name(BASE + M68K_EXECBASE_DEVICELIST, rexx) == 0 && find_name(BASE + M68K_EXECBASE_RESOURCELIST, rexx) == 0 && !native_findname,
          "DeviceList and ResourceList still give 0");
    list = 6144; n1 = 6200; n2 = 6240;
    put32(list, n1); put32(list + 4, 0); put32(list + 8, n2);
    put32(n1, n2); put32(n1 + 4, list); put32(n1 + 10, name_at(NAMES + 64, "alpha"));
    put32(n2, list + 4); put32(n2 + 4, n1); put32(n2 + 10, name_at(NAMES + 80, "beta"));
    check(find_name(list, name_at(NAMES + 96, "beta")) == n2 && find_name(list, name_at(NAMES + 112, "gamma")) == 0 && !native_findname,
          "a list in the program's memory is still searched there");
    printf("lookup: %u checks, %u failed\n", checks - before, failures - failed);
}

static void gil_signals(void)
{
    unsigned before = checks, failed = failures;

    reset();
    m68k_gil_obtain(&context);
    current = &waiting_task;
    schedule_owner = TRUE;
    m68k_gil_obtain(&context);
    schedule_owner = FALSE;
    check(handover && wait_steps == 2 && gil_owner() == &waiting_task,
          "guest SIGF_SINGLE and a timer wake leave the task waiting for the GIL grant");
    check(Wait(SIGF_SINGLE) == SIGF_SINGLE, "the guest still receives its SIGF_SINGLE after acquiring the GIL");
    if (handover)
    {
        m68k_gil_release(&context);
        check(gil_owner() == NULL, "the waiter can release the GIL after handover");
    }

    reset();
    struct TestCPU cpu = { .d = {SIGF_SINGLE | SIGF_M68KEMU}, .a = {[1] = 1} };
    thunk_exec_Signal(&context, &cpu);
    check(waiting_task.signals == SIGF_SINGLE, "guest Signal sends its bit and discards bit 2");
    current = &waiting_task;
    cpu.d[1] = SIGF_SINGLE | SIGF_M68KEMU;
    thunk_exec_SetSignal(&context, &cpu);
    check(waiting_task.signals == SIGF_SINGLE, "guest SetSignal cannot set bit 2");
    Signal(&waiting_task, SIGF_M68KEMU);
    cpu.d[0] = 0;
    cpu.d[1] = 0;
    check(thunk_exec_SetSignal(&context, &cpu) == SIGF_SINGLE, "SetSignal query hides pending bit 2");
    cpu.d[1] = SIGF_SINGLE | SIGF_M68KEMU;
    check(thunk_exec_SetSignal(&context, &cpu) == SIGF_SINGLE && waiting_task.signals == SIGF_M68KEMU,
          "guest SetSignal clears its bit and preserves the pending private wake");
    printf("GIL signals: %u checks, %u failed\n", checks - before, failures - failed);
}

#ifdef HAVE_GIL_HOLD
static void gil_hold_handoff(void)
{
    reset();
    m68k_gil_hold(&context);
    check(gil_owner() == &owner_task && context.gil.depth == 1, "lock-only hold owns a free GIL");

    current = &waiting_task;
    schedule_owner = TRUE;
    owner_release = m68k_gil_unhold;
    m68k_gil_obtain(&context);
    schedule_owner = FALSE;
    check(handover && wait_steps == 2 && gil_owner() == &waiting_task && context.gil.depth == 1,
          "lock-only unhold hands the GIL to the waiting guest");
    check(!context.gil.head && !context.gil.tail, "the grant removes the waiter from the queue");
    check(Wait(SIGF_SINGLE) == SIGF_SINGLE, "the waiter retains its guest signal");
    m68k_gil_release(&context);
    check(!gil_owner() && !context.gil.depth && !forbid_depth, "the waiter returns the GIL to its free state");
}
#endif

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--registers-only"))
    {
        register_preservation();
        return failures ? 1 : 0;
    }
    layout();
    nesting();
    register_preservation();
    lookup();
    gil_signals();
#ifdef HAVE_GIL_HOLD
    gil_hold_handoff();
#endif
    printf("execbase private: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
