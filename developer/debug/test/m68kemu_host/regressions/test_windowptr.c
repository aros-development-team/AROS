/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Record native CreateNewProc tags and inspect guest Process bytes
    through the selected DOS and Exec entries. The child is never run.
*/
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exec/types.h>

#include "constants.inc"
#include "m68kemu_offsets.h"

typedef IPTR BPTR;
#define BNULL ((BPTR)0)
#define SUPPRESSED ((APTR)(SIPTR)-1)

enum { EXEC_BASE = 0x800, GUEST_TAGS = 0x1000, GUEST_ENTRY = 0x1100, HEAP_START = 0x2000 };
enum { MANUAL_WINDOW = 1, WINDOWPTR_OFFSET = 184 };

struct Node { UBYTE ln_Type; };
struct Task { struct Node tc_Node; };
struct MsgPort { int unused; };
struct Process {
    struct Task pr_Task;
    BPTR pr_CLI;
    struct MsgPort pr_MsgPort;
    APTR pr_WindowPtr;
};
struct Window { int unused; };
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct M68KStructLayout { UWORD shadow_type; };
struct M68KGuestSeg { ULONG unused; };
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size, m68k_proc, m68k_argptr, seg_start, entry_point;
    ULONG windowptr;
    APTR windowptr_native;
    BOOL windowptr_set, low_guard, trace_calls, trace_end, shadow_full_logged;
    struct Task *emu_task;
    BOOL main_task_reused;
    struct { struct Task *task; } tasks[1];
    struct Process *native_procs[8];
    unsigned num_children;
    char program_name[32];
    UWORD num_shadows;
    struct {
        ULONG m68k_addr; APTR native_ptr; UWORD type; UBYTE saved_addr_only, exec_task;
    } shadow_map[M68KEMU_MAX_SHADOWS];
};
struct M68KChild {
    struct M68KEmuContext *ctx;
    ULONG entry, stack, stacksize, exitcode, exitdata, copy;
    struct M68KGuestSeg seg;
    struct Task *parent;
    ULONG handler_port[2];
    struct MsgPort *handler_native[2];
};
/* create_proc() copies the creator's pair; this fixture has no task states */
struct M68KTaskState { ULONG handler_port[2]; struct MsgPort *handler_native[2]; };
static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    (void)ctx;
    (void)task;
    return NULL;
}

static UBYTE arena[65536];
static struct M68KEmuContext context;
static struct Process parent, child;
static struct Task *current;
static struct Window manual_window, generated_window, foreign_window;
static ULONG heap_next, window_addr, generated_addr, alias_addr, unmapped_addr;
static IPTR window_data;
static unsigned window_tags, checks, failures;
static APTR child_data;

static void check(BOOL condition, const char *label)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        printf("FAIL: %s\n", label);
    }
}

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *label)
{ (void)ctx; (void)addr; (void)label; abort(); }
static void m68k_log(struct M68KEmuContext *ctx, const char *format, ...)
{ (void)ctx; (void)format; abort(); }

#include "accessors.inc"
#include "registry.inc"

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = heap_next;
    heap_next += (size + 3) & ~3u;
    assert(heap_next <= ctx->mem_size);
    memset(ctx->mem + addr, (flags & MEMF_CLEAR) ? 0 : 0xa5, size);
    return addr;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{ (void)ctx; (void)addr; (void)size; abort(); }

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout task = {TYPE_TASK};
    static const struct M68KStructLayout port = {TYPE_MSGPORT};
    static const struct M68KStructLayout window = {TYPE_WINDOW};

    if (!strcmp(name, "Task"))
        return &task;
    if (!strcmp(name, "MsgPort"))
        return &port;
    assert(!strcmp(name, "Window"));
    return &window;
}

static struct Task *FindTask(CONST_STRPTR name) { assert(!name); return current; }
#define THUNK_PTR(n) (cpu)
static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                        ULONG addr, APTR native)
{ (void)ctx; (void)layout; (void)addr; (void)native; }
static void m68k_task_stack(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{ (void)ctx; (void)addr; (void)task; }
static void m68k_process_streams(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{ (void)ctx; (void)addr; (void)task; }
static void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{ (void)ctx; (void)addr; (void)task; }
static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG addr)
{ (void)ctx; (void)task; (void)addr; }
/* The guest pr_MsgPort bytes are checked by the process port regression. */
static void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{ (void)ctx; (void)mproc; (void)task; }
static void m68k_set_child_stack(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task,
                                 ULONG lower, ULONG upper)
{ (void)ctx; (void)mproc; (void)task; (void)lower; (void)upper; }

#include "windowptr.inc"
#include "initial.inc"
#include "process.inc"
#include "tags.inc"

static struct Process *CreateNewProc(const struct TagItem *tags)
{
    unsigned i;

    child.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    child.pr_WindowPtr = parent.pr_WindowPtr == SUPPRESSED ? SUPPRESSED : NULL;
    window_data = 0;
    window_tags = 0;
    child_data = NULL;
    for (i = 0; i < 20 && tags[i].ti_Tag != TAG_DONE; i++)
    {
        if (tags[i].ti_Tag == NP_WindowPtr)
        {
            ++window_tags;
            window_data = tags[i].ti_Data;
            child.pr_WindowPtr = (APTR)window_data;
        }
        if (tags[i].ti_Tag == NP_UserData)
            child_data = (APTR)tags[i].ti_Data;
    }
    assert(i < 20 && child_data);
    return &child;
}

static APTR AllocVec(size_t size, ULONG flags)
{ return flags & MEMF_CLEAR ? calloc(1, size) : malloc(size); }
static void FreeVec(APTR ptr) { free(ptr); }
static void m68k_context_hold(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_bptr_drop_native(struct M68KEmuContext *ctx, BPTR b)
{ (void)ctx; assert(!b); }
static ULONG M68KEmu_GetD(void *cpu, int n) { return ((const ULONG *)cpu)[n]; }

/* The fixture supplies NP_Entry and never schedules the native child. */
static LONG child_entry(void) { abort(); }
static void m68k_native_proc_exit(IPTR rc, IPTR data) { (void)rc; (void)data; abort(); }
static void m68k_context_release(struct M68KEmuContext *ctx) { (void)ctx; abort(); }
static void Forbid(void) { abort(); }
static void Permit(void) { abort(); }
static BPTR m68k_bptr_in(struct M68KEmuContext *ctx, ULONG v) { (void)ctx; (void)v; abort(); }
static BPTR m68k_lock_in(struct M68KEmuContext *ctx, ULONG v, BOOL *ok) { (void)ctx; (void)v; (void)ok; abort(); }
static BPTR m68k_lock_read(struct M68KEmuContext *ctx, ULONG v, BOOL *ok) { (void)ctx; (void)v; (void)ok; abort(); }
static void m68k_lock_read_refused(struct M68KEmuContext *ctx, ULONG v, const char *what) { (void)ctx; (void)v; (void)what; abort(); }
static BPTR DupLock(BPTR lock) { (void)lock; abort(); }
static void UnLock(BPTR lock) { (void)lock; abort(); }
#if HAVE_FH_IN
static BPTR m68k_fh_in(struct M68KEmuContext *ctx, ULONG v, const char *what)
{ (void)ctx; (void)v; (void)what; abort(); }
#endif
static LONG GetSegListInfo(BPTR seg, struct TagItem *tags) { (void)seg; (void)tags; abort(); }
static ULONG M68KEmu_LoadHunks(struct M68KEmuContext *ctx, BPTR seg) { (void)ctx; (void)seg; abort(); }
static void M68KEmu_FreeHunks(struct M68KEmuContext *ctx, ULONG addr) { (void)ctx; (void)addr; abort(); }
static BOOL M68KEmu_SegListTake(struct M68KEmuContext *ctx, ULONG seg, struct M68KGuestSeg *out)
{ (void)ctx; (void)seg; (void)out; abort(); }
static void bug(const char *format, ...) { (void)format; abort(); }

/* create_proc carries an unused CPU argument on the baseline. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "create.inc"
#pragma GCC diagnostic pop

static ULONG register_object(APTR native, UWORD type)
{
    ULONG addr = M68KEmu_HeapAlloc(&context, M68K_SIZEOF_WINDOW_SHADOW, 0);
    if (!shadow_register(&context, addr, native, type))
        abort();
    return addr;
}

static ULONG start(APTR requester_window)
{
    memset(&context, 0, sizeof(context));
    memset(&parent, 0, sizeof(parent));
    memset(&child, 0, sizeof(child));
    context.mem = arena;
    context.mem_size = sizeof(arena);
    current = &parent.pr_Task;
    context.emu_task = current;
    parent.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    parent.pr_WindowPtr = requester_window;
    heap_next = HEAP_START;
    alias_addr = register_object(&manual_window, TYPE_MSGPORT);
    window_addr = register_object(&manual_window, MANUAL_WINDOW);
    generated_addr = register_object(&generated_window, TYPE_WINDOW);
    register_object(&foreign_window, TYPE_MSGPORT);
    unmapped_addr = M68KEmu_HeapAlloc(&context, M68K_SIZEOF_WINDOW_SHADOW, 0);
    m68k_write32(&context, 4, EXEC_BASE);
    init_this_task(&context, EXEC_BASE);
    return m68k_read32(&context, m68k_read32(&context, 4) + M68K_EXECBASE_THISTASK);
}

static BOOL field_is(ULONG proc, ULONG expected)
{
    const UBYTE bytes[] = { expected >> 24, expected >> 16, expected >> 8, expected };
    return proc && m68k_in_mem(&context, proc, WINDOWPTR_OFFSET + sizeof(bytes)) &&
        memcmp(arena + proc + WINDOWPTR_OFFSET, bytes, sizeof(bytes)) == 0;
}

static ULONG call_api(IPTR (*entry)(struct M68KEmuContext *, void *), void *cpu)
{
    m68k_sync_windowptr(&context);
    return (ULONG)entry(&context, cpu);
}

static void initial_fields(void)
{
    ULONG proc = start(SUPPRESSED);
    check(field_is(proc, 0xffffffff), "ThisTask: suppressed field bytes");
    proc = start(NULL);
    check(field_is(proc, 0), "ThisTask: NULL field bytes");
    proc = start(&manual_window);
    check(field_is(proc, window_addr), "ThisTask: manual Window field bytes");
    proc = start(&generated_window);
    check(field_is(proc, generated_addr), "ThisTask: generated Window field bytes");
    proc = start(&foreign_window);
    check(field_is(proc, 0), "ThisTask: no Window shadow for the native pointer");
}

enum WindowCase { SUPPRESS, DEFAULT, MANUAL, GENERATED, WRONG_TYPE, UNMAPPED, OMIT };

static void creation_case(enum WindowCase which, const char *label)
{
    ULONG guest_data, expected_field = 0;
    IPTR expected_data = 0;
    ULONG cpu[2] = {0, GUEST_TAGS};
    ULONG proc;
    BOOL projected;

    start(NULL);
    switch (which)
    {
    case SUPPRESS:
        expected_field = guest_data = 0xffffffff;
        expected_data = (IPTR)SUPPRESSED;
        break;
    case DEFAULT:
        parent.pr_WindowPtr = SUPPRESSED;
        guest_data = 0;
        break;
    case MANUAL:
        expected_field = guest_data = window_addr;
        expected_data = (IPTR)&manual_window;
        break;
    case GENERATED:
        expected_field = guest_data = generated_addr;
        expected_data = (IPTR)&generated_window;
        break;
    case WRONG_TYPE:
        guest_data = alias_addr;
        break;
    case UNMAPPED:
        guest_data = unmapped_addr;
        break;
    case OMIT:
        parent.pr_WindowPtr = SUPPRESSED;
        expected_field = 0xffffffff;
        guest_data = 0;
        break;
    default:
        abort();
    }
    m68k_write32(&context, GUEST_TAGS, NP_Entry);
    m68k_write32(&context, GUEST_TAGS + 4, GUEST_ENTRY);
    m68k_write32(&context, GUEST_TAGS + 8, which == OMIT ? TAG_IGNORE : NP_WindowPtr);
    m68k_write32(&context, GUEST_TAGS + 12, guest_data);
    m68k_write32(&context, GUEST_TAGS + 16, TAG_DONE);
    proc = call_api(API_CREATE_NEW_PROC, cpu);
    check(window_tags == (which != OMIT ? 1u : 0u) && window_data == expected_data, label);
    projected = field_is(proc, expected_field);
    if (!projected)
        printf("  Case: %s\n", label);
    check(projected, "CreateNewProc: returned Process field bytes");
    if (which == OMIT)
    {
        m68k_write32(&context, proc + WINDOWPTR_OFFSET, 0x12345678);
        current = &child.pr_Task;
        check(call_api(API_FIND_TASK, NULL) == proc && field_is(proc, 0x12345678),
              "FindTask: a cached child mirror keeps a guest write");
    }
    free(child_data);
}

static void round_trip(void)
{
    ULONG proc = start(NULL);
    ULONG field = proc + WINDOWPTR_OFFSET;
    ULONG saved;

    m68k_write32(&context, field, 0xffffffff);
    call_api(API_FIND_TASK, NULL);
    check(parent.pr_WindowPtr == SUPPRESSED, "guest -1 reaches native at full width");

    proc = start(SUPPRESSED);
    field = proc + WINDOWPTR_OFFSET;
    saved = m68k_read32(&context, field);
    m68k_write32(&context, field, 0xffffffff);
    call_api(API_FIND_TASK, NULL);
    m68k_write32(&context, field, 0);
    call_api(API_FIND_TASK, NULL);
    check(parent.pr_WindowPtr == NULL && field_is(proc, 0), "guest NULL permits requesters");
    m68k_write32(&context, field, saved);
    call_api(API_FIND_TASK, NULL);
    check(parent.pr_WindowPtr == SUPPRESSED && field_is(proc, 0xffffffff),
          "restoring saved guest bytes suppresses requesters again");
    m68k_write32(&context, field, 0);
    call_api(API_FIND_TASK, NULL);
    m68k_restore_windowptr(&context);
    check(parent.pr_WindowPtr == SUPPRESSED, "teardown restores the original native value");
}

int main(void)
{
    initial_fields();
    creation_case(SUPPRESS, "NP_WindowPtr: native-width -1");
    creation_case(DEFAULT, "NP_WindowPtr: explicit NULL overrides suppression");
    creation_case(MANUAL, "NP_WindowPtr: native pointer for a manual Window");
    creation_case(GENERATED, "NP_WindowPtr: native pointer for a generated Window");
    creation_case(WRONG_TYPE, "NP_WindowPtr: non-Window shadow passes NULL");
    creation_case(UNMAPPED, "NP_WindowPtr: unmapped address passes NULL");
    creation_case(OMIT, "NP_WindowPtr: omitted tag leaves native inheritance in effect");
    round_trip();
    printf("%u/%u checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
