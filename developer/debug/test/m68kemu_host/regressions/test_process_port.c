/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The guest Process's own port: the actual m68k_process_of(), the guest
    port helper and the Override ThisTask block of shadow_init_execbase,
    extracted by run_process_port.py, with controlled native tasks and
    ports. A 68k program reads pr_MsgPort (offset 92) of its guest Process,
    above all mp_SigBit, to Wait() for messages put to the process port:
    every byte of that port is checked, for a child Process and for the
    main one. The heap does not clear what it gives out, as the real one
    does not. This fixture does not model a native SDK layout, the CPU or
    message traffic.
*/
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int32_t LONG;
typedef uint64_t IPTR;
typedef uint64_t BPTR;
typedef void *APTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#include "constants.inc"
struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct Task { struct Node tc_Node; };
struct MsgPort { struct Node mp_Node; UBYTE mp_Flags, mp_SigBit; void *mp_SigTask; struct List mp_MsgList; };
struct Process { struct Task pr_Task; struct MsgPort pr_MsgPort; BPTR pr_CLI; };
struct M68KStructLayout { UWORD shadow_type; };
struct M68KEmuContext {
    UBYTE mem[16384]; ULONG bump, m68k_proc, seg_start, m68k_argptr;
    struct Task *emu_task;
    unsigned num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[16];
    char program_name[108];
};
static struct Process kid, child2, mainp, setup;
static struct Node queued;
static struct Task *current;
static struct M68KStructLayout task_layout = {1}, port_layout = {2};
static unsigned checks, failures;
static void check(int ok, const char *name)
{
    ++checks;
    if (!ok) { if (failures < 60) printf("FAIL: %s\n", name); ++failures; }
}
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG a)
{
    assert(a <= sizeof(ctx->mem) - 4);
    return ((ULONG)ctx->mem[a] << 24) | ((ULONG)ctx->mem[a + 1] << 16) | ((ULONG)ctx->mem[a + 2] << 8) | ctx->mem[a + 3];
}
static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v)
{
    assert(a <= sizeof(ctx->mem) - 4);
    ctx->mem[a] = (UBYTE)(v >> 24); ctx->mem[a + 1] = (UBYTE)(v >> 16);
    ctx->mem[a + 2] = (UBYTE)(v >> 8); ctx->mem[a + 3] = (UBYTE)v;
}
/* the heap gives out blocks with what was there before: not cleared */
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG n, ULONG flags)
{
    ULONG a = ctx->bump; (void)flags; n = (n + 3) & ~3u; assert(a + n <= sizeof(ctx->mem));
    ctx->bump += n; memset(ctx->mem + a, 0xA5, n); return a;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG a, ULONG n) { (void)ctx; (void)a; (void)n; }
static struct Task *FindTask(const void *name) { (void)name; return current; }
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    return !strcmp(name, "Task") ? &task_layout : &port_layout;
}
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG a, void *native, UWORD type)
{
    unsigned i = ctx->num_shadows++; assert(i < 16);
    ctx->shadow_map[i].m68k_addr = a; ctx->shadow_map[i].native_ptr = native; ctx->shadow_map[i].type = type; return a;
}
static void shadow_remove(struct M68KEmuContext *ctx, ULONG a)
{
    unsigned i;
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == a) { ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows]; return; }
}
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG a)
{
    unsigned i;
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == a) return ctx->shadow_map[i].native_ptr;
    return NULL;
}
/* The actual Task layout ends at 92, where pr_MsgPort starts. */
static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, ULONG a, void *native)
{
    (void)native; assert(layout == &task_layout && a + 92 <= sizeof(ctx->mem));
    memset(ctx->mem + a, 0, 92);
}
static void m68k_task_stack(struct M68KEmuContext *ctx, ULONG a, struct Task *task) { (void)ctx; (void)a; (void)task; }
static void m68k_process_streams(struct M68KEmuContext *ctx, ULONG a, struct Task *task) { (void)ctx; (void)a; (void)task; }
static void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG a, struct Task *task) { (void)ctx; (void)a; (void)task; }
static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG addr) { (void)ctx; (void)task; (void)addr; }
/* The guest pr_WindowPtr is checked by the windowptr regression. */
static void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc)
{ (void)ctx; (void)mproc; (void)proc; }
#include "port.inc"
#include "initial.inc"
#include "process.inc"

static void native_process(struct Process *p, UBYTE flags, UBYTE sigbit)
{
    memset(p, 0, sizeof(*p));
    p->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    p->pr_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    p->pr_MsgPort.mp_Flags = flags;
    p->pr_MsgPort.mp_SigBit = sigbit;
    p->pr_MsgPort.mp_SigTask = &p->pr_Task;
    /* a message waits at the native port: the guest list does not show it */
    p->pr_MsgPort.mp_MsgList.lh_Head = &queued;
    p->pr_MsgPort.mp_MsgList.lh_Tail = NULL;
    p->pr_MsgPort.mp_MsgList.lh_TailPred = &queued;
    p->pr_MsgPort.mp_MsgList.lh_Type = NT_MESSAGE;
}
static void reset(struct M68KEmuContext *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(ctx->mem, 0xA5, sizeof(ctx->mem));
    ctx->bump = 0x1000;
    native_process(&mainp, PA_SIGNAL, 13);
    native_process(&setup, PA_SIGNAL, 8);
    native_process(&kid, PA_SIGNAL, 11);
    native_process(&child2, PA_IGNORE, 8);
    current = &mainp.pr_Task; ctx->emu_task = current;
}
/* every field of the guest pr_MsgPort, each its own check */
static void expect_port(struct M68KEmuContext *ctx, ULONG proc, UBYTE flags, UBYTE sigbit, const char *who)
{
    ULONG mp = proc + M68K_PR_MSGPORT;
    char name[160];

#define EXPECT(cond, what) (snprintf(name, sizeof(name), "%s: %s", who, what), check(cond, name))
    EXPECT(ctx->mem[mp + 8] == NT_MSGPORT, "mp_Node.ln_Type is NT_MSGPORT");
    EXPECT(ctx->mem[mp + 14] == flags, "mp_Flags is the native mp_Flags");
    EXPECT(ctx->mem[mp + 15] == sigbit, "mp_SigBit is the native mp_SigBit");
    EXPECT(m68k_read32(ctx, mp + 16) == proc, "mp_SigTask is this guest Process");
    EXPECT(m68k_read32(ctx, mp + 20) == mp + 24, "mp_MsgList.lh_Head points to lh_Tail");
    EXPECT(m68k_read32(ctx, mp + 24) == 0, "mp_MsgList.lh_Tail is 0");
    EXPECT(m68k_read32(ctx, mp + 28) == mp + 20, "mp_MsgList.lh_TailPred points to lh_Head");
    EXPECT(ctx->mem[mp + 32] == NT_MESSAGE, "mp_MsgList.lh_Type is NT_MESSAGE");
#undef EXPECT
}

static void test_child(void)
{
    struct M68KEmuContext *ctx = calloc(1, sizeof(*ctx));
    unsigned before = failures;
    ULONG c, d, mp;

    assert(ctx);
    reset(ctx);
    c = m68k_process_of(ctx, &kid.pr_Task);
    check(c != 0 && shadow_lookup(ctx, c + M68K_PR_MSGPORT) == &kid.pr_MsgPort, "child: Process copy and its port registered");
    expect_port(ctx, c, PA_SIGNAL, 11, "child, signal bit 11");
    d = m68k_process_of(ctx, &child2.pr_Task);
    check(d != 0 && d != c, "second child: its own Process copy");
    expect_port(ctx, d, PA_IGNORE, 8, "second child, PA_IGNORE, signal bit 8");
    /* the program changes its own port; a later lookup leaves that alone */
    mp = c + M68K_PR_MSGPORT;
    ctx->mem[mp + 15] = 30;
    kid.pr_MsgPort.mp_SigBit = 12;
    check(m68k_process_of(ctx, &kid.pr_Task) == c, "child: a second lookup returns the same address");
    check(ctx->mem[mp + 15] == 30, "child: a second lookup keeps the mp_SigBit the program wrote");
    free(ctx);
    printf("GROUP child process port: %u failed\n", failures - before);
}

static void test_main(void)
{
    struct M68KEmuContext *ctx = calloc(1, sizeof(*ctx));
    unsigned before = failures;
    ULONG a, mp;

    assert(ctx);
    reset(ctx);
    strcpy(ctx->program_name, "port-fixture");
    initial_process_projection(ctx, 0x100);
    a = ctx->m68k_proc;
    check(a != 0 && m68k_read32(ctx, 0x100 + M68K_EXECBASE_THISTASK) == a, "main: initial Process published as ThisTask");
    expect_port(ctx, a, PA_SIGNAL, 13, "main as set up");
    check(m68k_process_of(ctx, &mainp.pr_Task) == a, "main: taken over at the first lookup");
    check(shadow_lookup(ctx, a + M68K_PR_MSGPORT) == &mainp.pr_MsgPort, "main: its port registered");
    expect_port(ctx, a, PA_SIGNAL, 13, "main taken over");
    mp = a + M68K_PR_MSGPORT;
    ctx->mem[mp + 15] = 29;
    check(m68k_process_of(ctx, &mainp.pr_Task) == a, "main: a second lookup returns the same address");
    check(ctx->mem[mp + 15] == 29, "main: a second lookup keeps the mp_SigBit the program wrote");
    free(ctx);

    /* the program runs in a process of its own: the Process set up by the
       caller is taken over by that one, whose port is the program's */
    ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    reset(ctx);
    current = &setup.pr_Task;
    initial_process_projection(ctx, 0x100);
    a = ctx->m68k_proc;
    check(a != 0, "main in its own process: initial Process set up");
    current = &mainp.pr_Task; ctx->emu_task = current;
    check(m68k_process_of(ctx, &mainp.pr_Task) == a, "main in its own process: taken over");
    expect_port(ctx, a, PA_SIGNAL, 13, "main in its own process, taken over");
    free(ctx);
    printf("GROUP main process port: %u failed\n", failures - before);
}

int main(void)
{
    test_child(); test_main();
    printf("process port: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
