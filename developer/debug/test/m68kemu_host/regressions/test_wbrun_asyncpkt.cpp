/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for WBStartup queueing order across emu_proc_entry(),
    setup_and_execute(), and M68KEmu_Execute():
      - No message may sit on pr_MsgPort while host setup DOS calls run
        (m68k_watchdog_start(), m68k_chipset_start() -> GetVar()), otherwise
        dos.library DoPkt()/WaitPkt() pulls WBStartup and raises AN_AsyncPkt.
      - WBStartup must be queued on pr_MsgPort before instruction 0 of the
        68k program executes (under both interpreter and engine).
      - When an engine refuses to start (eng_refused), WBStartup must not
        be queued and m68k_wbstartup_done() must still reply it once.
      - When a 68k program exits without taking WBStartup on the direct
        (stackSize == 0) path, m68k_wbstartup_done() must remove and reply it
        before UnLock(homeDir) sends a DOS packet.
*/

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <dos/bptr.h>
#include <exec/ports.h>
#include <utility/tagitem.h>

/* Provide minimal Process / WBStartup / NP_* host definitions without pulling
   target-only <dos/dosextens.h> (which requires generated <aros/config.h>). */
#define EXEC_TASKS_H
struct Task
{
    struct Node tc_Node;
    APTR tc_UserData;
    ULONG tc_SigAlloc;
    ULONG tc_SigWait;
    ULONG tc_SigRecvd;
};
struct Process
{
    struct Task pr_Task;
    struct MsgPort pr_MsgPort;
    BPTR pr_CLI;
    BPTR pr_CES;
};
struct WBArg
{
    BPTR wa_Lock;
    char *wa_Name;
};
struct WBStartup
{
    struct Message sm_Message;
    struct MsgPort *sm_Process;
    BPTR sm_Segment;
    LONG sm_NumArgs;
    char *sm_ToolWindow;
    struct WBArg *sm_ArgList;
};

#define NT_PROCESS     13U
#define TAG_IGNORE     1U
#define NP_Dummy       (0x80000000U + 1000U)
#define NP_FreeSeglist (NP_Dummy + 2U)
#define NP_Entry       (NP_Dummy + 3U)
#define NP_Input       (NP_Dummy + 4U)
#define NP_Output      (NP_Dummy + 5U)
#define NP_CloseInput  (NP_Dummy + 6U)
#define NP_CloseOutput (NP_Dummy + 7U)
#define NP_Error       (NP_Dummy + 8U)
#define NP_CloseError  (NP_Dummy + 9U)
#define NP_CurrentDir  (NP_Dummy + 10U)
#define NP_Name        (NP_Dummy + 12U)
#define NP_Cli         (NP_Dummy + 19U)
#define NP_Arguments   (NP_Dummy + 21U)
#define NP_HomeDir     (NP_Dummy + 23U)
#define NP_UserData    (NP_Dummy + 29U)
#define NP_Synchronous (NP_Dummy + 31U)

#define M68KEMU_HOST_WITH_MOIRA
#define M68KEMU_HOST_CUSTOM_WBSTARTUP

#include "config.inc"
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#include <proto/exec.h>

/* Route FindTask and GetVar through our Process / DoPkt() monitor before
   including m68kemu_host_stubs.inc (which compiles real m68kemu_chipset.c). */
static struct Task *wbrun_find_task(CONST_STRPTR name);
static LONG wbrun_get_var(CONST_STRPTR name, STRPTR buf, LONG size, ULONG flags);

#undef FindTask
#define FindTask(name) wbrun_find_task((name))
#undef GetVar
#define GetVar(name, buf, len, flags) wbrun_get_var((name), (buf), (len), (flags))

static struct Process g_proc;
static struct WBStartup g_wbmsg;
static unsigned g_checks = 0;
static unsigned g_failures = 0;
static unsigned g_async_pkt_alerts = 0;
static unsigned g_watchdog_starts = 0;
static unsigned g_watchdog_stops = 0;
static unsigned g_getvar_calls = 0;
static unsigned g_putmsgs = 0;
static unsigned g_replies = 0;
static unsigned g_unlocks = 0;
static unsigned g_first_insn_saw_wb = 0;
static unsigned g_first_insn_calls = 0;
static bool g_program_takes_wb = false;

static void check(bool ok, const char *what)
{
    g_checks++;
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void check_port_empty_for_dopkt(const char *who)
{
    if (!IsListEmpty(&g_proc.pr_MsgPort.mp_MsgList))
    {
        g_async_pkt_alerts++;
        std::fprintf(stderr, "  AN_AsyncPkt: %s found message on pr_MsgPort\n", who);
    }
}

static struct Task *wbrun_find_task(CONST_STRPTR)
{
    return &g_proc.pr_Task;
}

static LONG wbrun_get_var(CONST_STRPTR, STRPTR, LONG, ULONG)
{
    g_getvar_calls++;
    check_port_empty_for_dopkt("GetVar");
    return -1;
}

static void Forbid(void) {}
static void Permit(void) {}

static void AddTail(struct List *list, struct Node *node)
{
    struct Node *pred = list->lh_TailPred;
    node->ln_Succ = reinterpret_cast<struct Node *>(&list->lh_Tail);
    node->ln_Pred = pred;
    pred->ln_Succ = node;
    list->lh_TailPred = node;
}

static void Remove(struct Node *node)
{
    if (!node || !node->ln_Succ || !node->ln_Pred)
        return;
    node->ln_Pred->ln_Succ = node->ln_Succ;
    node->ln_Succ->ln_Pred = node->ln_Pred;
    node->ln_Succ = nullptr;
    node->ln_Pred = nullptr;
}

static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    g_putmsgs++;
    AddTail(&port->mp_MsgList, &msg->mn_Node);
}

static void ReplyMsg(struct Message *msg)
{
    (void)msg;
    g_replies++;
}

/* Host Exec thunk table: LVO -372 (GetMsg) runs at instruction 0 of the 68k
   program and records whether WBStartup is queued on pr_MsgPort. */
static IPTR thunk_probe_wb(struct M68KEmuContext *ctx, void *cpu)
{
    (void)cpu;
    g_first_insn_calls++;
    if (!IsListEmpty(&g_proc.pr_MsgPort.mp_MsgList) &&
        g_proc.pr_MsgPort.mp_MsgList.lh_Head == &g_wbmsg.sm_Message.mn_Node &&
        ctx->wb_queued)
    {
        g_first_insn_saw_wb++;
        if (g_program_takes_wb)
        {
            RemHead(&g_proc.pr_MsgPort.mp_MsgList);
            ctx->wb_queued = FALSE;
        }
    }
    return 42;
}

const struct M68KThunkEntry m68kemu_thunks_exec[] = { { 372, thunk_probe_wb } };
const ULONG m68kemu_thunks_exec_count = 1;
const struct M68KThunkEntry m68kemu_thunks_dos[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_dos_count = 0;
const struct M68KThunkEntry m68kemu_thunks_exec_gen[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_exec_gen_count = 0;
const struct M68KThunkEntry m68kemu_thunks_dos_gen[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_dos_gen_count = 0;

extern "C" {
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }
void m68k_gil_hold(struct M68KEmuContext *) {}
void m68k_gil_unhold(struct M68KEmuContext *) {}
void m68k_lock_retire(struct M68KEmuContext *, BPTR) {}
void m68k_home_done(struct M68KEmuContext *, BPTR) {}
BPTR m68k_main_home_borrowed(struct M68KEmuContext *) { return BNULL; }
void m68k_home_caller_set(struct M68KEmuContext *, BPTR) {}
void m68k_home_caller_done(struct M68KEmuContext *, BPTR) {}
void m68k_restore_windowptr(struct M68KEmuContext *) {}
ULONG shadow_init_execbase(struct M68KEmuContext *, ULONG, void *) { return 0; }
void shadow_destroy(struct M68KEmuContext *, const struct M68KStructLayout *, ULONG) {}

void m68k_watchdog_start(struct M68KEmuContext *ctx)
{
    (void)ctx;
    g_watchdog_starts++;
    /* Real m68k_watchdog_start() calls CreateNewProcTags(), which sends a
       DOS DupLock packet through me->pr_MsgPort. */
    check_port_empty_for_dopkt("m68k_watchdog_start");
}

void m68k_watchdog_stop(struct M68KEmuContext *ctx)
{
    (void)ctx;
    g_watchdog_stops++;
}
}

#include "m68kemu_host_stubs.inc"
#include "m68kemu_memory.c"

extern "C" {
#include "wbstartup.inc"
#if !HAVE_WBSTARTUP_QUEUE
void m68k_wbstartup_queue(struct M68KEmuContext *) {}
#endif
}

#include "m68kemu_moira.cpp"

/* Minimal DOS process helpers for real setup_and_execute() / emu_proc_entry(). */
static BPTR CurrentDir(BPTR lock) { return lock; }
static BPTR DupLock(BPTR lock) { return lock; }
static BPTR Input(void) { return BNULL; }
static BPTR Output(void) { return BNULL; }
static BPTR SetProgramDir(BPTR lock) { return lock; }
static BOOL UnLock(BPTR lock)
{
    (void)lock;
    g_unlocks++;
    check_port_empty_for_dopkt("UnLock");
    return TRUE;
}

static LONG emu_proc_entry(void);

static struct Process *CreateNewProc(const struct TagItem *tags)
{
    struct M68KEmuContext *ctx = nullptr;
    for (const struct TagItem *t = tags; t && t->ti_Tag != TAG_DONE; t++)
        if (t->ti_Tag == NP_UserData)
            ctx = reinterpret_cast<struct M68KEmuContext *>(t->ti_Data);
    g_proc.pr_Task.tc_UserData = ctx;
    (void)emu_proc_entry();
    return &g_proc;
}

#include "run_entry.inc"

/* ---- Minimal test engine (same interface as test_engine.cpp) -------------- */

struct TestDomain
{
    struct M68KEmuContext *ctx;
    bool no_cpu;
    ULONG cpus, runs, retired;
};

struct TestCPU
{
    TestDomain *dom;
    ULONG reg[M68KENG_REG_COUNT];
};

static LONG e_domain_create(const struct M68KEngHost *, APTR, struct M68KEngMap *, ULONG, struct M68KEngDomain **)
{
    return M68KENG_ERR_UNSUPPORTED;
}
static LONG e_domain_destroy(struct M68KEngDomain *domain)
{
    TestDomain *d = (TestDomain *)domain;
    return d->cpus ? M68KENG_ERR_STATE : M68KENG_OK;
}
static LONG e_invalidate(struct M68KEngDomain *, ULONG, ULONG) { return M68KENG_OK; }
static LONG e_cpu_create(struct M68KEngDomain *domain, APTR, struct M68KEngCPU **cpu)
{
    TestDomain *d = (TestDomain *)domain;
    if (d->no_cpu)
        return M68KENG_ERR_NOMEM;
    TestCPU *c = new TestCPU();
    std::memset(c, 0, sizeof(*c));
    c->dom = d;
    c->reg[M68KENG_REG_SR] = M68KENG_SR_AT_CREATE;
    d->cpus++;
    *cpu = reinterpret_cast<struct M68KEngCPU *>(c);
    return M68KENG_OK;
}
static LONG e_cpu_destroy(struct M68KEngCPU *cpu)
{
    TestCPU *c = (TestCPU *)cpu;
    c->dom->cpus--;
    delete c;
    return M68KENG_OK;
}
static LONG e_get_reg(struct M68KEngCPU *cpu, ULONG reg, ULONG *value)
{
    *value = ((TestCPU *)cpu)->reg[reg];
    return M68KENG_OK;
}
static LONG e_set_reg(struct M68KEngCPU *cpu, ULONG reg, ULONG value)
{
    ((TestCPU *)cpu)->reg[reg] = value;
    return M68KENG_OK;
}
static LONG e_run(struct M68KEngCPU *cpu, ULONG budget, struct M68KEngExit *x)
{
    TestCPU *c = (TestCPU *)cpu;
    TestDomain *d = c->dom;
    ULONG n = 0, pc = c->reg[M68KENG_REG_PC];

    d->runs++;
    x->opcode = x->vector = x->address = 0;
    x->text[0] = 0;
    while (n < budget)
    {
        UWORD op = m68k_read16(d->ctx, pc);
        if ((op & 0xF100) == 0x7000) /* MOVEQ #imm,Dn */
        {
            LONG v = (BYTE)(op & 0xFF);
            c->reg[M68KENG_REG_D0 + ((op >> 9) & 7)] = (ULONG)v;
            pc += 2;
            n++;
            continue;
        }
        x->reason = (op & 0xF000) == 0xA000 ? M68KENG_STOP_ALINE : M68KENG_STOP_UNSUPPORTED;
        x->opcode = op;
        break;
    }
    if (n >= budget)
        x->reason = M68KENG_STOP_BUDGET;
    c->reg[M68KENG_REG_PC] = pc;
    d->retired += n;
    x->pc = pc;
    x->retired = n;
    return M68KENG_OK;
}
static LONG e_get_stats(struct M68KEngDomain *domain, struct M68KEngStats *stats)
{
    TestDomain *d = (TestDomain *)domain;
    std::memset(stats, 0, sizeof(*stats));
    stats->size_of = sizeof(*stats);
    stats->cpus = d->cpus;
    stats->runs = d->runs;
    stats->retired = d->retired;
    return M68KENG_OK;
}

static const struct M68KEngOps test_eng_ops = {
    sizeof(struct M68KEngOps), M68KENG_ABI_MAJOR, M68KENG_ABI_MINOR, M68KENG_CAP_BASE, 16,
    "test engine",
    e_domain_create, e_domain_destroy, e_invalidate, e_cpu_create, e_cpu_destroy,
    e_get_reg, e_set_reg, e_run, e_get_stats,
    0, nullptr, nullptr, nullptr
};

/* ---- Test harness helpers ------------------------------------------------- */

static void reset_globals(void)
{
    std::memset(&g_proc, 0, sizeof(g_proc));
    g_proc.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    NEWLIST(&g_proc.pr_MsgPort.mp_MsgList);
    std::memset(&g_wbmsg, 0, sizeof(g_wbmsg));
    g_wbmsg.sm_Message.mn_Node.ln_Type = NT_MESSAGE;

    g_async_pkt_alerts = 0;
    g_watchdog_starts = 0;
    g_watchdog_stops = 0;
    g_getvar_calls = 0;
    g_putmsgs = 0;
    g_replies = 0;
    g_unlocks = 0;
    g_first_insn_saw_wb = 0;
    g_first_insn_calls = 0;
    g_program_takes_wb = false;
}

/* Write a tiny 68k program:
     MOVEQ #7,D0            (7007)
     JSR   -372(A6)         (4EAE FE8C) -> traps to thunk_probe_wb -> D0=42
     RTS                    (4E75)
*/
static ULONG plant_probe_program(struct M68KEmuContext *ctx)
{
    static const UWORD prog[] = { 0x7007, 0x4EAE, 0xFE8C, 0x4E75 };
    ULONG addr = M68KEmu_HeapAlloc(ctx, sizeof(prog), 0);
    for (unsigned i = 0; i < sizeof(prog) / sizeof(prog[0]); i++)
        m68k_write16(ctx, addr + i * 2, prog[i]);
    return addr;
}

static void test_traced_child_proc_path(void)
{
    struct M68KEmuLibBase base = {};
    reset_globals();
    g_program_takes_wb = true;

    struct M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    check(ctx != nullptr, "S1: context created");
    ctx->wb_startup = &g_wbmsg.sm_Message;
    ctx->trace_calls = TRUE;
    ULONG entry = plant_probe_program(ctx);

    LONG rc = setup_and_execute(ctx, entry, nullptr, 0, 40960, "wbprog", BNULL, &base);
    check(rc == 42, "S1: traced child proc returns 42");
    check(g_watchdog_starts == 1 && g_watchdog_stops == 1, "S1: watchdog started and stopped");
    check(g_getvar_calls >= 1, "S1: chipset settings GetVar ran during setup");
    check(g_async_pkt_alerts == 0, "S1: zero AN_AsyncPkt during watchdog/chipset setup");
    check(g_first_insn_calls == 1 && g_first_insn_saw_wb == 1,
          "S1: WBStartup queued on pr_MsgPort before 68k instruction 0");
    check(g_putmsgs == 1 && g_replies == 1, "S1: WBStartup queued once and replied once");
    check(IsListEmpty(&g_proc.pr_MsgPort.mp_MsgList), "S1: pr_MsgPort clean on exit");
    M68KEmu_DestroyContext(ctx);
}

static void test_traced_direct_path_untaken_and_unlock(void)
{
    struct M68KEmuLibBase base = {};
    reset_globals();
    g_program_takes_wb = false; /* exits without taking WBStartup */

    struct M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    check(ctx != nullptr, "S2: context created");
    ctx->wb_startup = &g_wbmsg.sm_Message;
    ctx->trace_calls = TRUE;
    ULONG entry = plant_probe_program(ctx);

    LONG rc = setup_and_execute(ctx, entry, nullptr, 0, 0, "wbdirect", (BPTR)1, &base);
    check(rc == 42, "S2: traced direct path returns 42");
    check(g_watchdog_starts == 1, "S2: watchdog ran on direct path");
    check(g_unlocks == 1, "S2: homeDir unlocked on exit");
    check(g_async_pkt_alerts == 0,
          "S2: zero AN_AsyncPkt during watchdog/chipset setup or homeDir UnLock");
    check(g_first_insn_saw_wb == 1, "S2: WBStartup queued before 68k instruction 0");
    check(g_putmsgs == 1 && g_replies == 1, "S2: untaken WBStartup removed and replied once");
    check(IsListEmpty(&g_proc.pr_MsgPort.mp_MsgList), "S2: pr_MsgPort clean on exit");
    M68KEmu_DestroyContext(ctx);
}

static void test_engine_refused_skips_queue(void)
{
    struct M68KEmuLibBase base = {};
    TestDomain dom = { nullptr, true, 0, 0, 0 };
    reset_globals();

    struct M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    check(ctx != nullptr, "S3: context created");
    dom.ctx = ctx;
    ctx->wb_startup = &g_wbmsg.sm_Message;
    ctx->trace_calls = TRUE;
    ctx->eng_ops = &test_eng_ops;
    ctx->eng_domain = reinterpret_cast<struct M68KEngDomain *>(&dom);
    ctx->eng_mode = M68KCPU_ENGINE;
    ctx->eng_run = TRUE;
    ULONG entry = plant_probe_program(ctx);

    LONG rc = setup_and_execute(ctx, entry, nullptr, 0, 40960, "wbjitfail", BNULL, &base);
    check(rc == -1 && ctx->eng_refused, "S3: refused engine returns -1 with eng_refused");
    check(g_async_pkt_alerts == 0, "S3: zero AN_AsyncPkt on refused engine");
    check(g_putmsgs == 0 && !ctx->wb_queued, "S3: refused engine never queues WBStartup");
    check(g_first_insn_calls == 0, "S3: 68k program does not execute when engine refused");
    check(g_replies == 1, "S3: m68k_wbstartup_done still replies WBStartup once");
    check(IsListEmpty(&g_proc.pr_MsgPort.mp_MsgList), "S3: pr_MsgPort clean");
    M68KEmu_DestroyContext(ctx);
}

static void test_engine_path_untraced_and_traced(void)
{
    for (int traced = 0; traced <= 1; traced++)
    {
        struct M68KEmuLibBase base = {};
        TestDomain dom = { nullptr, false, 0, 0, 0 };
        reset_globals();
        g_program_takes_wb = true;

        struct M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
        check(ctx != nullptr, traced ? "S4b: context created" : "S4a: context created");
        dom.ctx = ctx;
        ctx->wb_startup = &g_wbmsg.sm_Message;
        ctx->trace_calls = traced ? TRUE : FALSE;
        ctx->eng_ops = &test_eng_ops;
        ctx->eng_domain = reinterpret_cast<struct M68KEngDomain *>(&dom);
        ctx->eng_mode = M68KCPU_ENGINE;
        ctx->eng_run = TRUE;
        ULONG entry = plant_probe_program(ctx);

        LONG rc = setup_and_execute(ctx, entry, nullptr, 0, 40960, "wbjit", BNULL, &base);
        check(rc == 42, traced ? "S4b: traced engine run returns 42" : "S4a: untraced engine run returns 42");
        check(g_async_pkt_alerts == 0,
              traced ? "S4b: zero AN_AsyncPkt on traced engine run" : "S4a: zero AN_AsyncPkt on untraced engine run");
        check(g_first_insn_saw_wb == 1,
              traced ? "S4b: WBStartup queued before 68k code on traced engine" : "S4a: WBStartup queued before 68k code on untraced engine");
        check(g_replies == 1 && IsListEmpty(&g_proc.pr_MsgPort.mp_MsgList),
              traced ? "S4b: clean reply on traced engine" : "S4a: clean reply on untraced engine");
        M68KEmu_DestroyContext(ctx);
    }
}

static void test_trace_end_and_trace_after_msg(void)
{
    for (int mode = 0; mode < 2; mode++)
    {
        struct M68KEmuLibBase base = {};
        reset_globals();
        g_program_takes_wb = true;

        struct M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
        ctx->wb_startup = &g_wbmsg.sm_Message;
        if (mode == 0)
            ctx->trace_end = TRUE;
        else
            ctx->trace_after_msg = TRUE;
        ULONG entry = plant_probe_program(ctx);

        LONG rc = setup_and_execute(ctx, entry, nullptr, 0, 40960, "wbtrace", BNULL, &base);
        check(rc == 42 && g_watchdog_starts == 1 && g_async_pkt_alerts == 0 &&
              g_first_insn_saw_wb == 1 && g_replies == 1,
              mode == 0 ? "S5a: trace_end starts watchdog with empty pr_MsgPort"
                        : "S5b: trace_after_msg starts watchdog with empty pr_MsgPort");
        M68KEmu_DestroyContext(ctx);
    }
}

int main(void)
{
    test_traced_child_proc_path();
    test_traced_direct_path_untaken_and_unlock();
    test_engine_refused_skips_queue();
    test_engine_path_untraced_and_traced();
    test_trace_end_and_trace_after_msg();
    std::printf("wbrun_asyncpkt: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
