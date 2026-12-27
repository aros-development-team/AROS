/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Multi-task host regression for concurrent engine-busy waits (ops->run and
    ops->fpu_step across Paula audio MMIO GIL drops), Forbid()/Disable() and
    m68k_gil_obtain() protected-scope waits, fault/stop wakeup of waiters,
    and lazy FPU attach for callbacks and child tasks.
*/
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string>
#include <thread>
#include <vector>

#include <devices/audio.h>
#include <devices/timer.h>
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <hardware/intbits.h>
#include <proto/alib.h>

#define M68KEMU_HOST_WITH_MOIRA
#define M68KEMU_HOST_CUSTOM_IO
#define M68KEMU_HOST_CUSTOM_PORT_TWINS
#define M68KEMU_HOST_CUSTOM_PROCESS_OF
#define M68KEMU_HOST_CUSTOM_TASK_STATE
#define M68KEMU_HOST_CUSTOM_TS_DROP
#define M68KEMU_HOST_CUSTOM_GIL
#define M68KEMU_HOST_CUSTOM_PROGRAM_STOP
#define M68KEMU_HOST_CUSTOM_TASK_REMOVED

#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"
#include "config.inc"
#include "test_engine_busy_native.h"

#include <proto/exec.h>
#undef FindTask
#define FindTask(name) engine_busy_find_task(name)
#define Delay(ticks) engine_busy_delay(ticks)

/* Forward declarations for custom I/O used by m68kemu_chipset.c. */
static ULONG Wait(ULONG mask) { return engine_busy_wait(mask); }
static void Signal(struct Task *task, ULONG mask) { engine_busy_signal(task, mask); }

struct MsgPort *CreateMsgPort();
void DeleteMsgPort(struct MsgPort *port);
struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size);
void DeleteIORequest(struct IORequest *io);
LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags);
void CloseDevice(struct IORequest *io);
struct IORequest *CheckIO(struct IORequest *io);
void AbortIO(struct IORequest *io);
void WaitIO(struct IORequest *io);
void BeginIO(struct IORequest *io);
void SendIO(struct IORequest *io);
void DoIO(struct IORequest *io);
struct Message *GetMsg(struct MsgPort *port);
ULONG m68kemu_host_read_eclock(struct Device *, struct EClockVal *value);

#include "m68kemu_host_stubs.inc"
#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"

/* ---- Per-thread Exec task & signal emulation ------------------------------ */

struct HostTask
{
    struct Task task = {};
    std::mutex mu;
    std::condition_variable cv;
    ULONG signals = 0;
    bool waiting = false;
    bool hold_wait_return = false;
    ULONG wait_mask = 0;
    unsigned wait_count = 0;
    unsigned forbid_nest = 0;
    bool hold_delay_return = false, in_delay = false;
    ULONG delay_ticks = 0;
};

static thread_local HostTask *tls_task = nullptr;
static HostTask main_host_task;
static unsigned main_delay_ticks;
static bool native_timeout_logged;
static std::function<void()> on_main_delay;
static struct Task *fail_task_state_for;

static std::mutex g_event_mu;
static std::condition_variable g_event_cv;

static HostTask *current_host_task()
{
    return tls_task ? tls_task : &main_host_task;
}

extern "C" {

ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }

struct Task *engine_busy_find_task(CONST_STRPTR)
{
    return &current_host_task()->task;
}

void engine_busy_delay(ULONG ticks)
{
    HostTask *ht = current_host_task();
    if (ht == &main_host_task)
    {
        main_delay_ticks += ticks;
        if (on_main_delay)
            on_main_delay();
    }
    else
    {
        std::unique_lock<std::mutex> lk(ht->mu);
        ht->delay_ticks += ticks;
        if (ht->hold_delay_return)
        {
            ht->in_delay = true;
            ht->cv.notify_all();
            ht->cv.wait(lk, [&] { return !ht->hold_delay_return; });
            ht->in_delay = false;
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5 * ticks));
}

ULONG engine_busy_wait(ULONG mask)
{
    HostTask *ht = current_host_task();
    std::unique_lock<std::mutex> lk(ht->mu);
    if ((ht->signals & mask) == 0)
    {
        ht->waiting = true;
        ht->wait_mask = mask;
        ht->wait_count++;
        /* The observer holds g_event_mu while it checks ht->mu. */
        lk.unlock();
        {
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        }
        lk.lock();
        ht->cv.wait(lk, [&] {
            return !ht->hold_wait_return && (ht->signals & mask) != 0;
        });
        ht->waiting = false;
    }
    ULONG got = ht->signals & mask;
    ht->signals &= ~got;
    return got;
}

void engine_busy_signal(struct Task *task, ULONG mask)
{
    assert(task != nullptr);
    auto *ht = reinterpret_cast<HostTask *>(task);
    {
        std::lock_guard<std::mutex> lk(ht->mu);
        ht->signals |= mask;
    }
    ht->cv.notify_one();
}

void engine_busy_forbid(void)
{
    current_host_task()->forbid_nest++;
}

void engine_busy_permit(void)
{
    HostTask *ht = current_host_task();
    assert(ht->forbid_nest > 0);
    ht->forbid_nest--;
}

void engine_busy_gil_switch_task(struct M68KEmuContext *ctx)
{
    ctx->this_task = FindTask(NULL);
}

void engine_busy_removal_log(struct M68KEmuContext *, const char *fmt, ...)
{
    if (std::strstr(fmt, "did not leave a native call"))
        native_timeout_logged = true;
}

struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        if (ctx->tasks[i].task == task)
            return &ctx->tasks[i];
    return nullptr;
}

struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx)
{
    struct Task *me = FindTask(NULL);
    if (auto *ts = m68k_ts_find(ctx, me))
        return ts;
    if (me == fail_task_state_for)
        return &ctx->orphan;
    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        if (!ctx->tasks[i].task)
        {
            std::memset(&ctx->tasks[i], 0, sizeof(ctx->tasks[i]));
            ctx->tasks[i].task = me;
            ctx->tasks[i].running = TRUE;
            return &ctx->tasks[i];
        }
    return &ctx->orphan;
}

void m68k_ts_main(struct M68KEmuContext *ctx)
{
    ctx->emu_task = FindTask(NULL);
    std::memset(&ctx->tasks[0], 0, sizeof(ctx->tasks[0]));
    ctx->tasks[0].task = static_cast<struct Task *>(ctx->emu_task);
    ctx->tasks[0].running = TRUE;
}

void m68k_gil_publish_task(struct M68KEmuContext *, struct Task *, ULONG) {}
void m68k_blitter_task_drop(struct M68KEmuContext *, struct Task *) {}
/* Process layout for task exit and the extracted forget function. The reuse case has no shadows. */
struct Process { struct Task pr_Task; struct MsgPort pr_MsgPort; };
void m68k_devices_task_end(struct M68KEmuContext *, struct Task *, struct MsgPort *) {}
void m68k_socket_task_end(struct M68KEmuContext *, struct M68KTaskState *) {}
void m68k_task_stack(struct M68KEmuContext *, ULONG, struct Task *) {}

ULONG m68k_process_of(struct M68KEmuContext *ctx, struct Task *task)
{
    if (!ctx || !task)
        return 0;
    if (task == ctx->emu_task && ctx->m68k_proc)
        return ctx->m68k_proc;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].exec_task && ctx->shadow_map[i].native_ptr == task)
            return ctx->shadow_map[i].m68k_addr;
    return 0;
}

} /* extern "C" */

static void Forbid() { engine_busy_forbid(); }
static void Permit() { engine_busy_permit(); }
static unsigned unlinked_removals;

static void Remove(struct Node *node)
{
    if (!node->ln_Pred || !node->ln_Succ)
    {
        ++unlinked_removals;
        return;
    }
    node->ln_Pred->ln_Succ = node->ln_Succ;
    node->ln_Succ->ln_Pred = node->ln_Pred;
    node->ln_Succ = node->ln_Pred = nullptr;
}

static ULONG SetSignal(ULONG signals, ULONG mask)
{
    HostTask *ht = current_host_task();
    std::lock_guard<std::mutex> lk(ht->mu);
    ULONG old = ht->signals;
    ht->signals = (old & ~mask) | (signals & mask);
    return old;
}

extern "C" void m68k_home_done(struct M68KEmuContext *, BPTR) {}
extern "C" void m68k_context_release(struct M68KEmuContext *ctx)
{
    assert(ctx->alive);
    ctx->alive--;
}

#include "wait.inc"
#include "exec_task.inc"
#include "signal.inc"

#include "reuse.inc"

static bool is_task_waiting(HostTask &ht, ULONG mask, unsigned min_count = 1)
{
    std::lock_guard<std::mutex> lk(ht.mu);
    return ht.waiting && (ht.wait_mask & mask) != 0 && ht.wait_count >= min_count;
}

static unsigned task_wait_count(HostTask &ht)
{
    std::lock_guard<std::mutex> lk(ht.mu);
    return ht.wait_count;
}

static void reset_host_task(HostTask &ht)
{
    std::lock_guard<std::mutex> lk(ht.mu);
    ht.signals = 0;
    ht.waiting = false;
    ht.hold_wait_return = false;
    ht.wait_mask = 0;
    ht.wait_count = 0;
    ht.forbid_nest = 0;
    ht.hold_delay_return = ht.in_delay = false;
    ht.delay_ticks = 0;
}

/* ---- Controllable Paula audio.device host double -------------------------- */

static struct Device g_audio_device;

struct AudioGate
{
    std::mutex mu;
    std::condition_variable cv;
    bool hold_next = false;
    bool in_wait = false;
    bool release = false;
    bool manual_release = false;
    bool finished = false;
    unsigned wait_entries = 0;

    void reset()
    {
        std::lock_guard<std::mutex> lk(mu);
        hold_next = false;
        in_wait = false;
        release = false;
        manual_release = false;
        finished = false;
        wait_entries = 0;
    }

    void arm(bool manual = false)
    {
        std::lock_guard<std::mutex> lk(mu);
        hold_next = true;
        in_wait = false;
        release = false;
        manual_release = manual;
        finished = false;
    }

    bool wait_for_entry(int ms = 500)
    {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return in_wait; });
    }

    bool wait_for_entry_or_finish()
    {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return in_wait || finished; });
        return in_wait;
    }

    void finish()
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            finished = true;
        }
        cv.notify_all();
    }

    bool held()
    {
        std::lock_guard<std::mutex> lk(mu);
        return in_wait && !release;
    }

    void release_io()
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            release = true;
        }
        cv.notify_all();
    }

    void park()
    {
        std::unique_lock<std::mutex> lk(mu);
        in_wait = true;
        wait_entries++;
        cv.notify_all();
        auto released = [this] { return release; };
        if (manual_release)
            cv.wait(lk, released);
        else
            cv.wait_for(lk, std::chrono::milliseconds(1500), released);
        in_wait = false;
    }
};

static AudioGate g_audio_gate;
static AudioGate *audio_abort_gate;

struct MsgPort *CreateMsgPort()
{
    auto *p = static_cast<struct MsgPort *>(std::calloc(1, sizeof(struct MsgPort)));
    if (p)
    {
        p->mp_Node.ln_Type = NT_MSGPORT;
        p->mp_Flags = PA_SIGNAL;
        p->mp_SigBit = SIGB_M68KEMU;
        p->mp_SigTask = FindTask(NULL);
        NEWLIST(&p->mp_MsgList);
    }
    return p;
}

void DeleteMsgPort(struct MsgPort *port) { std::free(port); }

struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size)
{
    auto *io = static_cast<struct IORequest *>(std::calloc(1, size));
    if (io)
        io->io_Message.mn_ReplyPort = port;
    return io;
}

static struct Device delay_device;
enum class DelayTimer { disabled, complete, pending };
static DelayTimer delay_timer = DelayTimer::disabled;
static unsigned delay_aborts, delay_closes, delay_deletes;
static struct IORequest *watched_delay;

void DeleteIORequest(struct IORequest *io)
{
    if (io && io->io_Device == &delay_device)
        ++delay_deletes;
    std::free(io);
}

LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG)
{
    if (name && std::strcmp(reinterpret_cast<const char *>(name), AUDIONAME) == 0)
    {
        auto *ia = reinterpret_cast<struct IOAudio *>(io);
        io->io_Device = &g_audio_device;
        io->io_Unit = reinterpret_cast<struct Unit *>(static_cast<IPTR>(0x000Fu));
        ia->ioa_AllocKey = 0x42;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        return 0;
    }
    if (delay_timer != DelayTimer::disabled && unit == UNIT_MICROHZ && name &&
        std::strcmp(reinterpret_cast<const char *>(name), TIMERNAME) == 0)
    {
        io->io_Device = &delay_device;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        return 0;
    }
    return -1;
}

void CloseDevice(struct IORequest *io)
{
    if (io->io_Device == &delay_device)
        ++delay_closes;
}

struct IORequest *CheckIO(struct IORequest *io)
{
    return io->io_Message.mn_Node.ln_Type == NT_MESSAGE ? nullptr : io;
}

static void reply_delay_timer(struct IORequest *io)
{
    auto *port = io->io_Message.mn_ReplyPort;
    auto &list = port->mp_MsgList;
    auto &node = io->io_Message.mn_Node;
    node.ln_Pred = list.lh_TailPred;
    node.ln_Succ = reinterpret_cast<struct Node *>(&list.lh_Tail);
    list.lh_TailPred->ln_Succ = &node;
    list.lh_TailPred = &node;
    node.ln_Type = NT_REPLYMSG;
    Signal(static_cast<struct Task *>(port->mp_SigTask), 1UL << port->mp_SigBit);
}

void AbortIO(struct IORequest *io)
{
    if (io->io_Device == &delay_device && CheckIO(io))
        return;
    if (audio_abort_gate && io->io_Command == CMD_WRITE)
        audio_abort_gate->park();
    if (io == watched_delay)
        ++delay_aborts;
    io->io_Error = IOERR_ABORTED;
    if (io->io_Device == &delay_device)
        reply_delay_timer(io);
    else
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
}

void BeginIO(struct IORequest *io)
{
    io->io_Error = 0;
    if (io->io_Command == CMD_WRITE)
    {
        io->io_Flags &= ~IOF_QUICK;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        return;
    }
    if (io->io_Command == ADCMD_PERVOL || io->io_Command == CMD_FLUSH)
    {
        std::lock_guard<std::mutex> lk(g_audio_gate.mu);
        if (g_audio_gate.hold_next)
        {
            g_audio_gate.hold_next = false;
            io->io_Flags &= ~IOF_QUICK;
            io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
            return;
        }
    }
    io->io_Flags |= IOF_QUICK;
    io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
}

void WaitIO(struct IORequest *io)
{
    if (io->io_Device == &delay_device)
    {
        Remove(&io->io_Message.mn_Node);
        return;
    }
    if (io->io_Message.mn_Node.ln_Type == NT_MESSAGE &&
        (io->io_Command == ADCMD_PERVOL || io->io_Command == CMD_FLUSH))
        g_audio_gate.park();
    io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
}

void SendIO(struct IORequest *io)
{
    if (io->io_Device == &delay_device)
    {
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        if (delay_timer == DelayTimer::complete)
            reply_delay_timer(io);
    }
    else
        BeginIO(io);
}
void DoIO(struct IORequest *io)
{
    BeginIO(io);
    if (!(io->io_Flags & IOF_QUICK))
        WaitIO(io);
}
struct Message *GetMsg(struct MsgPort *) { return nullptr; }
ULONG m68kemu_host_read_eclock(struct Device *, struct EClockVal *value)
{
    *value = {};
    return 0;
}

/* ---- Strict ENGINE.md v1.1 FPU stand-in engine ---------------------------- */

struct TestDomain;

struct TestCPU
{
    TestDomain *domain;
    APTR host_cpu;
    ULONG id;
    ULONG reg[M68KENG_REG_COUNT];
    M68KEngFPUState fpu;
    bool fpu_live;
};

struct FPURecord
{
    ULONG cpu_id;
    ULONG pc;
    ULONG sr;
    ULONG fpsr;
    ULONG fpcr;
    UQUAD fp0;
    bool from_run;
    bool reset_bank;
    bool cleared_bank;
    bool null_frame;
    ULONG runs;
};

static bool has_fp_bank(const M68KEngFPUState &state, UWORD sign_exp, UQUAD significand)
{
    for (unsigned i = 0; i < 8; i++)
        if (state.fp_sign_exp[i] != sign_exp || state.fp_significand[i] != significand)
            return false;
    return state.fpcr == 0 && state.fpsr == 0 && state.fpiar == 0;
}

struct TestDomain
{
    std::mutex mu;
    const M68KEngHost *host = nullptr;
    APTR host_domain = nullptr;
    const M68KEngMap *map = nullptr;
    int in_flight = 0;
    ULONG err_state_count = 0;
    ULONG cpus = 0;
    ULONG made = 0;
    ULONG create_attempts = 0;
    ULONG fail_creates = 0;
    ULONG destroyed_cpus = 0;
    ULONG invalidations = 0;
    ULONG fpu_steps = 0;
    ULONG runs = 0;
    ULONG mmio_runs = 0, mmio_stops = 0;
    bool callback_returned = false;
    bool callback_kept_yield_request = false;
    ULONG state_gets = 0;
    ULONG state_sets = 0;
    ULONG post_stop_ops = 0;
    bool record_post_stop = false;

    /* The counters change inside the callbacks of the double, on whatever
       thread calls the engine. Read one under the lock. */
    ULONG count(ULONG TestDomain::*field)
    {
        std::lock_guard<std::mutex> lk(mu);
        return this->*field;
    }

    /* Per-scenario actions triggered inside run() or fpu_step(). */
    ULONG mmio_run_pc = 0;
    ULONG mmio_run_addr = 0;
    UWORD mmio_run_val = 0;
    int mmio_run_repeat = 0;
    bool mmio_run_fault = false;

    ULONG mmio_fpu_pc = 0;
    ULONG mmio_fpu_addr = 0;
    UWORD mmio_fpu_val = 0;
    bool saw_active_in_fpu_step = false;
    bool saw_caller_in_fpu_step = false;

    std::vector<std::string> events;
    std::vector<FPURecord> fp_log;

    void log_event(const char *ev)
    {
        events.emplace_back(ev);
    }
};

static LONG eng_domain_create(const M68KEngHost *host, APTR host_domain,
                              M68KEngMap *map, ULONG, M68KEngDomain **out)
{
    auto *d = reinterpret_cast<TestDomain *>(*out);
    d->host = host;
    d->host_domain = host_domain;
    d->map = map;
    return M68KENG_OK;
}

static LONG eng_domain_destroy(M68KEngDomain *dom)
{
    auto *d = reinterpret_cast<TestDomain *>(dom);
    std::lock_guard<std::mutex> lk(d->mu);
    if (d->cpus || d->in_flight)
        return M68KENG_ERR_STATE;
    return M68KENG_OK;
}

static LONG eng_invalidate(M68KEngDomain *dom, ULONG, ULONG)
{
    auto *d = reinterpret_cast<TestDomain *>(dom);
    std::lock_guard<std::mutex> lk(d->mu);
    if (d->in_flight)
    {
        d->err_state_count++;
        d->log_event("invalidate:ERR_STATE");
        return M68KENG_ERR_STATE;
    }
    if (d->record_post_stop)
        d->post_stop_ops++;
    d->invalidations++;
    d->log_event("invalidate");
    return M68KENG_OK;
}

static LONG eng_cpu_create(M68KEngDomain *dom, APTR host_cpu, M68KEngCPU **out)
{
    auto *d = reinterpret_cast<TestDomain *>(dom);
    std::lock_guard<std::mutex> lk(d->mu);
    d->create_attempts++;
    if (d->in_flight)
    {
        d->err_state_count++;
        d->log_event("cpu_create:ERR_STATE");
        *out = nullptr;
        return M68KENG_ERR_STATE;
    }
    if (d->record_post_stop)
        d->post_stop_ops++;
    if (d->fail_creates)
    {
        d->fail_creates--;
        *out = nullptr;
        return M68KENG_ERR_NOMEM;
    }
    auto *c = new TestCPU();
    c->domain = d;
    c->host_cpu = host_cpu;
    c->id = ++d->made;
    c->reg[M68KENG_REG_SR] = M68KENG_SR_AT_CREATE;
    c->fpu.size_of = sizeof(c->fpu);
    c->fpu.version = M68KENG_FPU_STATE_V1;
    c->fpu.internal_version = M68KENG_FPU_INTERNAL_V1;
    for (UWORD &sign_exp : c->fpu.fp_sign_exp)
        sign_exp = 0x7FFF;
    for (UQUAD &significand : c->fpu.fp_significand)
        significand = UINT64_MAX;
    d->cpus++;
    d->log_event("cpu_create");
    *out = reinterpret_cast<M68KEngCPU *>(c);
    return M68KENG_OK;
}

static LONG eng_cpu_destroy(M68KEngCPU *cpu)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    auto *d = c->domain;
    {
        std::lock_guard<std::mutex> lk(d->mu);
        if (d->in_flight)
        {
            d->err_state_count++;
            d->log_event("cpu_destroy:ERR_STATE");
            return M68KENG_ERR_STATE;
        }
        d->cpus--;
        d->destroyed_cpus++;
        d->log_event("cpu_destroy");
    }
    delete c;
    return M68KENG_OK;
}

static LONG eng_get_reg(M68KEngCPU *cpu, ULONG reg, ULONG *value)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    if (reg >= M68KENG_REG_COUNT)
        return M68KENG_ERR_ARG;
    *value = c->reg[reg];
    return M68KENG_OK;
}

static LONG eng_set_reg(M68KEngCPU *cpu, ULONG reg, ULONG value)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    if (reg >= M68KENG_REG_COUNT)
        return M68KENG_ERR_ARG;
    c->reg[reg] = value;
    return M68KENG_OK;
}

static LONG eng_fpu_get_state(M68KEngCPU *cpu, M68KEngFPUState *state)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    auto *d = c->domain;
    std::lock_guard<std::mutex> lk(d->mu);
    if (d->in_flight)
    {
        d->err_state_count++;
        d->log_event("fpu_get_state:ERR_STATE");
        return M68KENG_ERR_STATE;
    }
    if (d->record_post_stop)
        d->post_stop_ops++;
    *state = c->fpu;
    d->state_gets++;
    d->log_event("fpu_get_state");
    return M68KENG_OK;
}

static LONG eng_fpu_set_state(M68KEngCPU *cpu, const M68KEngFPUState *state)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    auto *d = c->domain;
    std::lock_guard<std::mutex> lk(d->mu);
    if (d->in_flight)
    {
        d->err_state_count++;
        d->log_event("fpu_set_state:ERR_STATE");
        return M68KENG_ERR_STATE;
    }
    if (d->record_post_stop)
        d->post_stop_ops++;
    c->fpu = *state;
    c->fpu_live = true;
    d->state_sets++;
    d->log_event("fpu_set_state");
    return M68KENG_OK;
}

static LONG eng_run(M68KEngCPU *cpu, ULONG, M68KEngExit *ex)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    auto *d = c->domain;
    ULONG pc = c->reg[M68KENG_REG_PC];
    ULONG mmio_addr = 0;
    UWORD mmio_val = 0;
    bool do_mmio = false;
    bool do_fault = false;

    {
        std::lock_guard<std::mutex> lk(d->mu);
        if (d->in_flight)
        {
            d->err_state_count++;
            d->log_event("run:ERR_STATE");
            return M68KENG_ERR_STATE;
        }
        if (d->record_post_stop)
            d->post_stop_ops++;
        d->in_flight++;
        d->runs++;
        if (d->mmio_run_pc && pc == d->mmio_run_pc)
        {
            do_mmio = true;
            mmio_addr = d->mmio_run_addr;
            mmio_val = d->mmio_run_val;
            do_fault = d->mmio_run_fault;
            if (d->mmio_run_repeat > 0)
            {
                d->mmio_run_repeat--;
                d->mmio_run_val = static_cast<UWORD>((d->mmio_run_val + 1) & 63);
            }
            else
                d->mmio_run_pc = 0;
            d->mmio_run_fault = false;
        }
        d->log_event("run:enter");
    }

    if (do_mmio)
    {
        /* Host MMIO write to Paula register: may drop the GIL and block in WaitIO. */
        const ULONG stop = d->host->write(d->host_domain, c->host_cpu, mmio_addr, 2, mmio_val, pc);
        {
            std::lock_guard<std::mutex> lk(d->mu);
            d->mmio_runs++;
        }
        if (stop || do_fault)
        {
            {
                std::lock_guard<std::mutex> lk(d->mu);
                d->in_flight--;
                if (stop)
                    d->mmio_stops++;
                d->log_event("run:fault");
            }
            ex->reason = stop ? M68KENG_STOP_HOST : M68KENG_STOP_FAULT;
            ex->pc = pc;
            ex->opcode = 0x4E71;
            std::snprintf(ex->text, sizeof(ex->text), "injected fault during MMIO");
            return M68KENG_OK;
        }
        bool repeat_stay = false;
        {
            std::lock_guard<std::mutex> lk(d->mu);
            repeat_stay = (d->mmio_run_pc == pc);
        }
        ULONG next_pc = repeat_stay ? pc : pc + 2;
        c->reg[M68KENG_REG_PC] = next_pc;
        ex->reason = M68KENG_STOP_BUDGET;
        ex->pc = next_pc;
        ex->retired = 1;
        {
            std::lock_guard<std::mutex> lk(d->mu);
            d->in_flight--;
            d->log_event("run:leave");
        }
        return M68KENG_OK;
    }

    /* Decline everything else so Moira takes Line-F / A-line / RTS cleanly. */
    UWORD op = static_cast<UWORD>((d->map->base[pc] << 8) | d->map->base[pc + 1]);
    ex->pc = pc;
    ex->opcode = op;
    ex->retired = 0;
    if ((op & 0xF000) == 0xF000)
    {
        ex->reason = M68KENG_STOP_EXCEPTION;
        ex->vector = 11;
    }
    else if ((op & 0xF000) == 0xA000)
    {
        ex->reason = M68KENG_STOP_ALINE;
    }
    else
    {
        ex->reason = M68KENG_STOP_UNSUPPORTED;
    }
    {
        std::lock_guard<std::mutex> lk(d->mu);
        d->in_flight--;
        d->log_event("run:leave");
    }
    return M68KENG_OK;
}

static LONG eng_fpu_step(M68KEngCPU *cpu, M68KEngFPUStep *step)
{
    auto *c = reinterpret_cast<TestCPU *>(cpu);
    auto *d = c->domain;
    auto *ctx = static_cast<M68KEmuContext *>(d->host_domain);
    ULONG mmio_addr = 0;
    UWORD mmio_val = 0;
    bool do_mmio = false;

    {
        std::lock_guard<std::mutex> lk(d->mu);
        if (d->in_flight)
        {
            d->err_state_count++;
            d->log_event("fpu_step:ERR_STATE");
            return M68KENG_ERR_STATE;
        }
        if (d->record_post_stop)
            d->post_stop_ops++;
        d->in_flight++;
        d->fpu_steps++;
        d->fp_log.push_back({c->id, step->pc, step->sr, c->fpu.fpsr, c->fpu.fpcr,
                             c->fpu.fp_significand[0], false,
                             has_fp_bank(c->fpu, 0x7FFF, UINT64_MAX), has_fp_bank(c->fpu, 0, 0),
                             !c->fpu_live, d->runs});
        c->fpu.fpsr++;
        c->fpu_live = true;
        if (d->mmio_fpu_pc && step->pc == d->mmio_fpu_pc)
        {
            do_mmio = true;
            mmio_addr = d->mmio_fpu_addr;
            mmio_val = d->mmio_fpu_val;
            d->mmio_fpu_pc = 0;
            d->saw_active_in_fpu_step = (ctx->eng_active != FALSE);
#if HAVE_ENG_WAIT_IDLE
            d->saw_caller_in_fpu_step = (ctx->eng_caller == FindTask(NULL));
#else
            d->saw_caller_in_fpu_step = false;
#endif
        }
        d->log_event("fpu_step:enter");
    }

    if (do_mmio)
        d->host->write(d->host_domain, c->host_cpu, mmio_addr, 2, mmio_val, step->pc);

    step->d[3] = 0x89ABCDEFu;
    step->a[2] += 12;
    step->next_pc = step->pc + 4;

    {
        std::lock_guard<std::mutex> lk(d->mu);
        d->in_flight--;
        d->log_event("fpu_step:leave");
    }
    return M68KENG_OK;
}

static LONG eng_get_stats(M68KEngDomain *, M68KEngStats *st)
{
    std::memset(st, 0, sizeof(*st));
    st->size_of = sizeof(*st);
    return M68KENG_OK;
}

static const M68KEngOps g_fpu_ops = {
    sizeof(M68KEngOps),
    M68KENG_ABI_MAJOR,
    M68KENG_ABI_MINOR_FPU,
    M68KENG_CAP_BASE | M68KENG_CAP_FPU,
    4,
    reinterpret_cast<CONST_STRPTR>("engine-busy test double"),
    eng_domain_create,
    eng_domain_destroy,
    eng_invalidate,
    eng_cpu_create,
    eng_cpu_destroy,
    eng_get_reg,
    eng_set_reg,
    eng_run,
    eng_get_stats,
    M68KENG_FPU_PROFILE_68040,
    eng_fpu_get_state,
    eng_fpu_set_state,
    eng_fpu_step,
};

/* ---- Test accounting and helpers ------------------------------------------ */

static unsigned g_group_checks = 0, g_group_failures = 0;
static unsigned g_total_checks = 0, g_total_failures = 0;

static void check(bool ok, const char *label)
{
    g_group_checks++;
    g_total_checks++;
    if (!ok)
    {
        std::printf("  FAIL: %s\n", label);
        g_group_failures++;
        g_total_failures++;
    }
}

static void finish_group(const char *name)
{
    std::printf("%s: %u checks, %u failed\n", name, g_group_checks, g_group_failures);
    g_group_checks = 0;
    g_group_failures = 0;
}

static ULONG write_words(M68KEmuContext *ctx, const UWORD *code, size_t n)
{
    ULONG addr = M68KEmu_HeapAlloc(ctx, static_cast<ULONG>(n * 2), MEMF_CLEAR);
    for (size_t i = 0; i < n; i++)
        m68k_write16(ctx, addr + static_cast<ULONG>(i * 2), code[i]);
    return addr;
}

static M68KEmuContext *make_ctx(M68KEmuLibBase *base, TestDomain *d)
{
    M68KEmuContext *ctx = M68KEmu_CreateContext(base);
    assert(ctx != nullptr);
    m68k_gil_init(ctx);
    m68k_ts_main(ctx);

    ULONG sysbase = M68KEmu_HeapAlloc(ctx, 1024, MEMF_CLEAR);
    assert(sysbase >= 0x1000);
    ctx->m68k_sysbase = sysbase;
    m68k_write32_raw(ctx, 4, sysbase);
    m68k_write16(ctx, M68KEMU_RTE_ADDR, M68K_OP_RTE);
    m68k_write32_raw(ctx, M68K_VEC_LINEA, M68KEMU_RTE_ADDR);
    m68k_write16(ctx, M68KEMU_FAULT_STUB, 0xA0FF);
    for (unsigned v = 2; v < 48; v++)
        if (v != 10)
            m68k_write32_raw(ctx, v * 4, M68KEMU_FAULT_STUB);
    ctx->low_guard = TRUE;
    ctx->running = TRUE;

    ctx->eng_mode = M68KCPU_ENGINE;
    ctx->eng_run = TRUE;
    ctx->eng_ops = &g_fpu_ops;
    ctx->eng_host.size_of = sizeof(ctx->eng_host);
    ctx->eng_host.abi_major = M68KENG_ABI_MAJOR;
    ctx->eng_host.abi_minor = M68KENG_ABI_MINOR;
    ctx->eng_host.read = M68KEmu_EngineRead;
    ctx->eng_host.write = M68KEmu_EngineWrite;
    ctx->eng_host.fpu_profile = M68KENG_FPU_PROFILE_68040;
    ctx->eng_map.size_of = sizeof(ctx->eng_map);
    ctx->eng_map.base = ctx->mem;
    ctx->eng_map.size = ctx->mem_size;
    M68KEngDomain *dom = reinterpret_cast<M68KEngDomain *>(d);
    LONG st = g_fpu_ops.domain_create(&ctx->eng_host, ctx, &ctx->eng_map,
                                      M68KENG_CAP_BASE | M68KENG_CAP_FPU, &dom);
    assert(st == M68KENG_OK);
    ctx->eng_domain = dom;

    /* Prime Paula audio channel 0 so AUD0VOL / DMACON triggers paula_control(). */
    ULONG sample = M68KEmu_HeapAlloc(ctx, 64, MEMF_CHIP | MEMF_CLEAR);
    assert(sample >= M68KEMU_HEAP_BASE && sample < M68KEMU_CHIP_END);
    m68k_chipset_start(ctx);
    m68k_gil_obtain(ctx);
    m68k_chipset_write16(ctx, 0x0A0, static_cast<UWORD>(sample >> 16));
    m68k_chipset_write16(ctx, 0x0A2, static_cast<UWORD>(sample));
    m68k_chipset_write16(ctx, 0x0A4, 16);
    m68k_chipset_write16(ctx, 0x0A6, 300);
    m68k_chipset_write16(ctx, 0x0A8, 64);
    m68k_chipset_write16(ctx, 0x096, 0x8201);
    m68k_gil_release(ctx);
    return ctx;
}

static void destroy_ctx_clean(M68KEmuContext *ctx)
{
    /* Free nested CPUs of all task slots while holding the GIL before context teardown. */
    m68k_gil_obtain(ctx);
    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        if (ctx->tasks[i].task)
            M68KEmu_FreeNestCpus(ctx, &ctx->tasks[i]);
    m68k_gil_release(ctx);
    M68KEmu_DestroyContext(ctx);
}

static void setup_cpu_at(AROSMoira &cpu, ULONG pc, ULONG sp, UWORD sr = 0x2000)
{
    cpu.setModel(Model::M68LC040);
    cpu.reset();
    cpu.setSR(sr);
    cpu.setA(7, sp);
    cpu.engSetPC(pc);
}

/* Execute until the engine slice at run_pc + 2 runs (the leading NOP at
   run_pc lets Moira clear State::CHECK_IRQ set by setSR()). */
static void run_mmio_slice(AROSMoira &cpu, ULONG run_pc)
{
    for (int i = 0; i < 4 && cpu.getPC0() < run_pc + 4 && !cpu.ctx->faulted; i++)
        cpu.runGuestInstructions(false);
}

static bool wait_for_delay(HostTask &task)
{
    std::unique_lock<std::mutex> lk(task.mu);
    return task.cv.wait_for(lk, std::chrono::seconds(2), [&] { return task.in_delay; });
}

static void resume_delay(HostTask &task)
{
    std::lock_guard<std::mutex> lk(task.mu);
    task.hold_delay_return = false;
    task.cv.notify_all();
}

static void wait_blocked_or_done(HostTask &ht, std::atomic<bool> &done,
                                 unsigned min_count = 1, ULONG mask = SIGF_M68KEMU)
{
    std::unique_lock<std::mutex> lk(g_event_mu);
    g_event_cv.wait_for(lk, std::chrono::milliseconds(600), [&] {
        return done.load() || is_task_waiting(ht, mask, min_count);
    });
}

static void publish_checkpoint(std::atomic<bool> &checkpoint)
{
    std::lock_guard<std::mutex> lk(g_event_mu);
    checkpoint.store(true);
    g_event_cv.notify_all();
}

static void wait_for_checkpoint(const std::function<bool()> &reached)
{
    std::unique_lock<std::mutex> lk(g_event_mu);
    g_event_cv.wait(lk, reached);
}

/* macOS secondary pthreads default to 512 KB, which Moira::createJumpTable
   under -O0 AddressSanitizer can exceed. Give each test task a 4 MB stack. */
class WorkerThread
{
    pthread_t tid_ = {};
    bool joined_ = true;

    struct Payload { std::function<void()> fn; };
    static void *trampoline(void *arg)
    {
        std::unique_ptr<Payload> p(static_cast<Payload *>(arg));
        p->fn();
        return nullptr;
    }

public:
    explicit WorkerThread(std::function<void()> fn) : joined_(false)
    {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 4u * 1024u * 1024u);
        auto *p = new Payload{std::move(fn)};
        int rc = pthread_create(&tid_, &attr, trampoline, p);
        pthread_attr_destroy(&attr);
        assert(rc == 0);
        (void)rc;
    }

    ~WorkerThread()
    {
        if (!joined_)
            join();
    }

    void join()
    {
        if (!joined_)
        {
            pthread_join(tid_, nullptr);
            joined_ = true;
        }
    }
};

/* ---- Group 1: FPU callback + nested + irq_active / raised IPL ------------- */

static ULONG g_nested_inner_pc = 0;

static IPTR nested_cb_thunk(M68KEmuContext *ctx, void *cpu)
{
    ULONG regs[15] = {};
    return M68KEmu_Call68k(ctx, cpu, g_nested_inner_pc, regs);
}

static void group1_fpu_callbacks()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    const UWORD fpu_ret88[] = {0xF200, 0x0000, 0x7058, 0x4E75};     /* FPU; MOVEQ #88,D0; RTS */
    const UWORD int_then_call[] = {0x4E90, 0x4E75};                 /* JSR (A0); RTS */
    const UWORD fpu_then_call[] = {0xF200, 0x0000, 0x4E90, 0x4E75}; /* FPU; JSR (A0); RTS */
    const UWORD thunk_code[] = {0xA000, 0x0000, 0x0000, 0x0000};
    const M68KThunkEntry thunks[] = {{6, nested_cb_thunk}};

    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG fpu_pc = write_words(ctx, fpu_ret88, 4);
    ULONG int_nest_pc = write_words(ctx, int_then_call, 2);
    ULONG fpu_nest_pc = write_words(ctx, fpu_then_call, 4);
    ULONG thunk_pc = write_words(ctx, thunk_code, 4);

    ctx->num_libs = 1;
    ctx->libs[0].jt_start = thunk_pc;
    ctx->libs[0].m68k_addr = thunk_pc + 6;
    ctx->libs[0].thunks = thunks;
    ctx->libs[0].num_thunks = 1;

    HostTask task_a, task_b;
    reset_host_task(task_a);
    reset_host_task(task_b);

    /* Case 1a: FPU callback while Task A is out in DMACON/AUD0VOL WaitIO -> waits, sees caller FP state. */
    d.mmio_run_pc = run_pc + 2;
    d.mmio_run_addr = 0xDFF0A8;
    d.mmio_run_val = 20;
    g_audio_gate.arm();

    std::atomic<bool> b_done{false};
    ULONG ret_2a = 0;

    /* Prepare Task B's outer CPU with known FP registers first while engine is idle. */
    std::unique_ptr<AROSMoira> outer_b;
    WorkerThread tb_setup([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        outer_b = std::make_unique<AROSMoira>(ctx);
        setup_cpu_at(*outer_b, run_pc, ctx->stack_top - 0x400);
        check(outer_b->engAttach(), "1a: outer_b attached");
        auto *tc = reinterpret_cast<TestCPU *>(outer_b->eng_cpu->cpu);
        tc->fpu.fpsr = 0x21;
        tc->fpu.fpcr = 0x33;
        tc->fpu.fp_significand[0] = 0x800000000000BEEFULL;
        m68k_gil_release(ctx);
    });
    tb_setup.join();

    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_a(ctx);
            setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
            run_mmio_slice(cpu_a, run_pc);
            cpu_a.engDrop();
        }
        m68k_gil_release(ctx);
    });
    check(g_audio_gate.wait_for_entry(), "1a: Task A in Paula WaitIO");

    WorkerThread tb([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        ULONG regs[15] = {};
        ret_2a = M68KEmu_Call68k(ctx, outer_b.get(), fpu_pc, regs);
        m68k_gil_release(ctx);
        b_done.store(true);
        std::lock_guard<std::mutex> elk(g_event_mu);
        g_event_cv.notify_all();
    });

    wait_blocked_or_done(task_b, b_done);
    check(is_task_waiting(task_b, SIGF_M68KEMU) && !b_done.load(),
          "1a: FPU callback blocked in Wait(SIGF_M68KEMU) while engine active");

    g_audio_gate.release_io();
    ta.join();
    tb.join();

    check(ret_2a == 88 && !ctx->faulted && d.err_state_count == 0,
          "1a: FPU callback woke and completed cleanly (D0=88, no ERR_STATE)");
    check(!d.fp_log.empty() && d.fp_log.back().fpsr == 0x21 &&
          d.fp_log.back().fpcr == 0x33 && d.fp_log.back().fp0 == 0x800000000000BEEFULL,
          "1a: FPU callback saw outer_b's exact FP registers");

    /* Case 1b: Nested FPU callback inside an integer-only intermediate callback during eng_active. */
    if (!ctx->faulted)
    {
        size_t log_before = d.fp_log.size();
        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 22;
        g_audio_gate.arm();
        g_nested_inner_pc = fpu_pc;
        b_done.store(false);
        ULONG ret_2b = 0;

        WorkerThread ta2([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), "1b: Task A in Paula WaitIO");

        WorkerThread tb2([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            ULONG regs[15] = {};
            regs[8] = thunk_pc; /* A0 = thunk */
            ret_2b = M68KEmu_Call68k(ctx, outer_b.get(), int_nest_pc, regs);
            m68k_gil_release(ctx);
            b_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });

        wait_blocked_or_done(task_b, b_done);
        check(is_task_waiting(task_b, SIGF_M68KEMU) && !b_done.load(),
              "1b: nested FPU callback inside integer callback blocked while engine active");

        g_audio_gate.release_io();
        ta2.join();
        tb2.join();

        check(ret_2b == 88 && !ctx->faulted && d.err_state_count == 0,
              "1b: nested FPU callback completed cleanly");
        check(d.fp_log.size() == log_before + 1 && d.fp_log.back().fpsr == 0x21 &&
              d.fp_log.back().fp0 == 0x800000000000BEEFULL,
              "1b: nested FPU callback walked past integer-only middle callback to outer_b");
    }

    /* Case 1c: Nested FPU callback inside FPU callback sees direct caller's modified FP state. */
    if (!ctx->faulted)
    {
        size_t log_before = d.fp_log.size();
        g_nested_inner_pc = fpu_pc;
        ULONG ret_2c = 0;

        WorkerThread tb3([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            ULONG regs[15] = {};
            regs[8] = thunk_pc;
            ret_2c = M68KEmu_Call68k(ctx, outer_b.get(), fpu_nest_pc, regs);
            m68k_gil_release(ctx);
        });
        tb3.join();

        check(ret_2c == 88 && !ctx->faulted && d.err_state_count == 0,
              "1c: nested FPU inside FPU callback completed cleanly");
        check(d.fp_log.size() == log_before + 2 &&
              d.fp_log[log_before].fpsr == 0x21 &&
              d.fp_log[log_before + 1].fpsr == 0x22,
              "1c: inner callback saw middle callback's updated FPSR (0x22, not outer 0x21)");
    }

    /* Case 1d: FPU callback under irq_active and guest-raised IPL (SR=0x2700) waits cleanly (1b). */
    if (!ctx->faulted)
    {
        for (int mode = 0; mode < 2; mode++)
        {
            size_t log_before = d.fp_log.size();
            d.mmio_run_pc = run_pc + 2;
            d.mmio_run_addr = 0xDFF0A8;
            d.mmio_run_val = static_cast<UWORD>(24 + mode);
            g_audio_gate.arm();
            b_done.store(false);
            ULONG ret_2d = 0;

            WorkerThread ta3([&] {
                tls_task = &task_a;
                m68k_gil_obtain(ctx);
                {
                    AROSMoira cpu_a(ctx);
                    setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                    run_mmio_slice(cpu_a, run_pc);
                    cpu_a.engDrop();
                }
                m68k_gil_release(ctx);
            });
            check(g_audio_gate.wait_for_entry(),
                  mode == 0 ? "1d-irq: Task A in Paula WaitIO" : "1d-ipl: Task A in Paula WaitIO");

            WorkerThread tb4([&] {
                tls_task = &task_b;
                m68k_gil_obtain(ctx);
                if (mode == 0)
                    ctx->chipset.irq_active = (1U << 3);
                else
                    outer_b->setSR(0x2700);
                ULONG regs[15] = {};
                ret_2d = M68KEmu_Call68k(ctx, outer_b.get(), fpu_pc, regs);
                if (mode == 0)
                    ctx->chipset.irq_active = 0;
                else
                    outer_b->setSR(0x2000);
                m68k_gil_release(ctx);
                b_done.store(true);
                std::lock_guard<std::mutex> elk(g_event_mu);
                g_event_cv.notify_all();
            });

            wait_blocked_or_done(task_b, b_done);
            check(is_task_waiting(task_b, SIGF_M68KEMU) && !b_done.load(),
                  mode == 0 ? "1d-irq: callback under irq_active blocked on eng_waiters"
                            : "1d-ipl: callback under SR=0x2700 blocked on eng_waiters");

            g_audio_gate.release_io();
            ta3.join();
            tb4.join();

            check(ret_2d == 88 && !ctx->faulted && d.err_state_count == 0,
                  mode == 0 ? "1d-irq: callback under irq_active completed cleanly"
                            : "1d-ipl: callback under SR=0x2700 completed cleanly");
            check(d.fp_log.size() == log_before + 1 && d.fp_log.back().fpsr == 0x21 &&
                  (mode == 0 || (d.fp_log.back().sr & 0x0700) == 0x0700),
                  mode == 0 ? "1d-irq: saw caller FP state under irq_active"
                            : "1d-ipl: preserved SR=0x2700 and saw caller FP state");
        }
    }

    if (outer_b)
    {
        WorkerThread tb_drop([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            outer_b->engDrop();
            outer_b.reset();
            m68k_gil_release(ctx);
        });
        tb_drop.join();
    }

    destroy_ctx_clean(ctx);
    finish_group("group1 fpu callbacks");
}

/* ---- Group 2: Peer Line-F step while engine is out in Paula MMIO write ---- */

static void group2_peer_linef()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    const UWORD linef_prog[] = {0xF200, 0x0000, 0x4E71, 0x4E71};
    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG fpu_pc = write_words(ctx, linef_prog, 4);

    HostTask task_a, task_b;
    reset_host_task(task_a);
    reset_host_task(task_b);

    std::unique_ptr<AROSMoira> cpu_b;
    WorkerThread tb_init([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        cpu_b = std::make_unique<AROSMoira>(ctx);
        setup_cpu_at(*cpu_b, fpu_pc, ctx->stack_top - 0x400, 0x2300);
        cpu_b->setA(2, 0x4000);
        cpu_b->setD(3, 0x11111111);
        check(cpu_b->engAttach(), "2: peer cpu_b attached");
        m68k_gil_release(ctx);
    });
    tb_init.join();

    d.mmio_run_pc = run_pc + 2;
    d.mmio_run_addr = 0xDFF0A8;
    d.mmio_run_val = 36;
    g_audio_gate.arm();

    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_a(ctx);
            setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
            run_mmio_slice(cpu_a, run_pc);
            cpu_a.engDrop();
        }
        m68k_gil_release(ctx);
    });
    check(g_audio_gate.wait_for_entry(), "2: Task A in Paula WaitIO");

    std::atomic<bool> b_done{false};
    WorkerThread tb([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        cpu_b->engFallback();
        m68k_gil_release(ctx);
        b_done.store(true);
        std::lock_guard<std::mutex> elk(g_event_mu);
        g_event_cv.notify_all();
    });

    wait_blocked_or_done(task_b, b_done);
    check(is_task_waiting(task_b, SIGF_M68KEMU) && !b_done.load(),
          "2: peer Line-F step blocked on eng_waiters while engine active");

    g_audio_gate.release_io();
    ta.join();
    tb.join();

    check(!ctx->faulted && !ctx->eng_fault && d.err_state_count == 0,
          "2: peer Line-F completed without fault or ERR_STATE");
    check(cpu_b->getPC0() == fpu_pc + 4 && cpu_b->getPC() == fpu_pc + 4 &&
          cpu_b->getIRD() == 0x4E71,
          "2: peer PC and prefetch advanced past Line-F instruction");
    check(cpu_b->getD(3) == 0x89ABCDEFu && cpu_b->getA(2) == 0x400Cu &&
          cpu_b->getSR() == 0x2300,
          "2: peer registers D3, A2, and SR intact");

    WorkerThread tb_drop([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        cpu_b->engDrop();
        cpu_b.reset();
        m68k_gil_release(ctx);
    });
    tb_drop.join();

    destroy_ctx_clean(ctx);
    finish_group("group2 peer linef");
}

/* ---- Group 3: Forbid/Disable + m68k_gil_obtain restore + deadlock (a) ----- */

static BYTE guest_idnest(M68KEmuContext *ctx)
{
    return static_cast<BYTE>(ctx->mem[ctx->m68k_sysbase + M68K_EXECBASE_IDNESTCNT]);
}

static BYTE guest_tdnest(M68KEmuContext *ctx)
{
    return static_cast<BYTE>(ctx->mem[ctx->m68k_sysbase + M68K_EXECBASE_TDNESTCNT]);
}

static void group3_forbid_disable()
{
    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    const UWORD fpu_prog[] = {0xF200, 0x0000, 0x4E71, 0x4E71};

    /* Case 3a: Forbid() and 3b: Disable() entered while engine active, followed by FPU. */
    for (int use_disable = 0; use_disable < 2; use_disable++)
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);
        ULONG run_pc = write_words(ctx, nop_prog, 3);
        ULONG fpu_pc = write_words(ctx, fpu_prog, 4);
        HostTask task_a, task_b;
        reset_host_task(task_a);
        reset_host_task(task_b);

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = static_cast<UWORD>(40 + use_disable);
        g_audio_gate.arm();

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), use_disable ? "3b: Task A in WaitIO" : "3a: Task A in WaitIO");

        std::atomic<bool> b_done{false};
        std::atomic<bool> scope_entered{false};
        IPTR scope_result = 0;
        LONG forbid_inside = -1, disable_inside = -1;
        BYTE td_inside = -99, id_inside = -99;
        LONG forbid_after = -1, disable_after = -1;
        BYTE td_after = -99, id_after = -99;

        WorkerThread tb([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_b(ctx);
                setup_cpu_at(cpu_b, fpu_pc, ctx->stack_top - 0x400);
                cpu_b.setD(0, 0xCAFEBABEu);
                scope_result = use_disable ? engine_busy_thunk_Disable(ctx, &cpu_b)
                                           : engine_busy_thunk_Forbid(ctx, &cpu_b);
                scope_entered.store(true);
                forbid_inside = ctx->forbid;
                disable_inside = ctx->disable;
                td_inside = guest_tdnest(ctx);
                id_inside = guest_idnest(ctx);
                cpu_b.engFallback();
                if (use_disable)
                    engine_busy_thunk_Enable(ctx, &cpu_b);
                else
                    engine_busy_thunk_Permit(ctx, &cpu_b);
                forbid_after = ctx->forbid;
                disable_after = ctx->disable;
                td_after = guest_tdnest(ctx);
                id_after = guest_idnest(ctx);
                cpu_b.engDrop();
            }
            m68k_gil_release(ctx);
            b_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });

        wait_blocked_or_done(task_b, b_done);
        check(is_task_waiting(task_b, SIGF_M68KEMU) && !scope_entered.load() && g_audio_gate.held(),
              use_disable ? "3b: Disable() blocked before incrementing counts"
                          : "3a: Forbid() blocked before incrementing counts");
        m68k_gil_obtain(ctx);
        check(ctx->forbid == 0 && ctx->disable == 0,
              use_disable ? "3b: ctx->forbid/disable stayed 0 while waiting"
                          : "3a: ctx->forbid/disable stayed 0 while waiting");
        m68k_gil_release(ctx);

        g_audio_gate.release_io();
        ta.join();
        tb.join();

        check(static_cast<ULONG>(scope_result) == 0xCAFEBABEu,
              use_disable ? "3b: Disable preserved D0" : "3a: Forbid preserved D0");
        check(!ctx->faulted && d.err_state_count == 0,
              use_disable ? "3b: Disable + FPU + Enable succeeded with zero ERR_STATE"
                          : "3a: Forbid + FPU + Permit succeeded with zero ERR_STATE");
        if (use_disable)
            check(forbid_inside == 1 && disable_inside == 1 && id_inside == 0 && td_inside == -1,
                  "3b: Disable counts (forbid=1, disable=1, IDNestCnt=0, TDNestCnt=-1)");
        else
            check(forbid_inside == 1 && disable_inside == 0 && td_inside == 0 && id_inside == -1,
                  "3a: Forbid counts (forbid=1, disable=0, TDNestCnt=0, IDNestCnt=-1)");
        check(forbid_after == 0 && disable_after == 0 && td_after == -1 && id_after == -1,
              use_disable ? "3b: counts restored after Enable()" : "3a: counts restored after Permit()");
        destroy_ctx_clean(ctx);
    }

    /* Case 3c: Task C saved Forbid() restored in m68k_gil_obtain() while Task A is eng_active. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);
        ULONG run_pc = write_words(ctx, nop_prog, 3);
        ULONG fpu_pc = write_words(ctx, fpu_prog, 4);
        HostTask task_a, task_c;
        reset_host_task(task_a);
        reset_host_task(task_c);

        /* Task C takes Forbid() while engine is idle, then releases GIL (saving ts->forbid=1). */
        WorkerThread tc_forbid([&] {
            tls_task = &task_c;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_c(ctx);
                setup_cpu_at(cpu_c, fpu_pc, ctx->stack_top - 0x600);
                engine_busy_thunk_Forbid(ctx, &cpu_c);
                check(ctx->forbid == 1, "3c: Task C entered Forbid while engine idle");
                cpu_c.engDrop();
            }
            m68k_gil_release(ctx);
        });
        tc_forbid.join();

        auto *ts_c = m68k_ts_find(ctx, &task_c.task);
        check(ts_c && ts_c->forbid == 1 && ctx->forbid == 0,
              "3c: release saved ts_c->forbid=1 and zeroed ctx->forbid");

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 45;
        g_audio_gate.arm();

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), "3c: Task A in Paula WaitIO");

        std::atomic<bool> c_done{false};
        LONG c_forbid_after_obtain = -1;
        WorkerThread tc_resume([&] {
            tls_task = &task_c;
            m68k_gil_obtain(ctx);
            c_forbid_after_obtain = ctx->forbid;
            {
                AROSMoira cpu_c(ctx);
                setup_cpu_at(cpu_c, fpu_pc, ctx->stack_top - 0x600);
                cpu_c.engFallback();
                engine_busy_thunk_Permit(ctx, &cpu_c);
                cpu_c.engDrop();
            }
            m68k_gil_release(ctx);
            c_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });

        wait_blocked_or_done(task_c, c_done);
        check(is_task_waiting(task_c, SIGF_M68KEMU) && !c_done.load(),
              "3c: m68k_gil_obtain blocked Task C with saved Forbid while engine active");
        check(ctx->forbid == 0 && ctx->disable == 0 && ts_c->forbid == 1,
              "3c: store order preserved (ctx->forbid=0, ts_c->forbid=1 while raw lock dropped)");

        g_audio_gate.release_io();
        ta.join();
        tc_resume.join();

        check(c_forbid_after_obtain == 1 && ctx->forbid == 0 && ts_c->forbid == 0 &&
              !ctx->faulted && d.err_state_count == 0,
              "3c: Task C resumed with forbid=1, ran FPU, and balanced Permit()");
        destroy_ctx_clean(ctx);
    }

    /* Case 3d (deadlock order a): Task B owns bound Paula port; Task A in run() under Forbid
       enters paula_wait_idle() for Task B; Task B finishes WaitIO and releases port; Task A
       re-acquires GIL (eng_caller == A bypasses wait!) and completes run(). */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);
        ULONG run_pc = write_words(ctx, nop_prog, 3);
        HostTask task_a, task_b;
        reset_host_task(task_a);
        reset_host_task(task_b);

        g_audio_gate.arm();
        WorkerThread tb_bind([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            /* Direct Paula write under forbid==0 binds p->port->mp_SigTask = task_b and drops GIL. */
            m68k_chipset_write16(ctx, 0x0A8, 50);
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), "3d: Task B bound Paula port and dropped GIL");

        std::atomic<bool> a_done{false};
        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 51;
        WorkerThread ta_wait([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                /* Give Task A a Forbid count too, verifying eng_caller == me bypasses wait in m68k_gil_obtain! */
                engine_busy_thunk_Forbid(ctx, &cpu_a);
                run_mmio_slice(cpu_a, run_pc);
                engine_busy_thunk_Permit(ctx, &cpu_a);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
            a_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });

        wait_blocked_or_done(task_a, a_done);
        check(is_task_waiting(task_a, SIGF_M68KEMU) && !a_done.load(),
              "3d: Task A inside run() blocked in paula_wait_idle() for Task B's bound port");

        g_audio_gate.release_io();
        tb_bind.join();
        ta_wait.join();

        check(a_done.load() && !ctx->faulted && ctx->forbid == 0 && d.err_state_count == 0,
              "3d: deadlock order (a) completed cleanly without self-wait or fault");
        destroy_ctx_clean(ctx);
    }

    finish_group("group3 forbid disable");
}

/* ---- Group 4: Fault or stop while two tasks wait -------------------------- */

static void group4_fault_and_stop()
{
    /* Case 4a: Engine caller faults while TWO peers wait on eng_waiters. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
        const UWORD fpu_prog[] = {0xF200, 0x0000, 0x702A, 0x4E75};
        ULONG run_pc = write_words(ctx, nop_prog, 3);
        ULONG fpu_pc = write_words(ctx, fpu_prog, 4);
        ULONG child_stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096;

        HostTask task_a, task_b, task_c;
        reset_host_task(task_a);
        reset_host_task(task_b);
        reset_host_task(task_c);

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 12;
        d.mmio_run_fault = true;
        g_audio_gate.arm();

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), "4a: Task A in Paula WaitIO");

        std::atomic<bool> b_done{false}, c_done{false};
        ULONG c_ret = 999;

        WorkerThread tb([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_b(ctx);
                setup_cpu_at(cpu_b, fpu_pc, ctx->stack_top - 0x400);
                cpu_b.engFallback();
                cpu_b.engDrop();
            }
            m68k_gil_release(ctx);
            b_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });
        wait_blocked_or_done(task_b, b_done);

        WorkerThread tc([&] {
            tls_task = &task_c;
            m68k_gil_obtain(ctx);
            ULONG regs[15] = {};
            c_ret = M68KEmu_RunTask(ctx, fpu_pc, child_stack, regs);
            m68k_gil_release(ctx);
            c_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });
        wait_blocked_or_done(task_c, c_done);
        check(is_task_waiting(task_b, SIGF_M68KEMU) && is_task_waiting(task_c, SIGF_M68KEMU) &&
              !b_done.load() && !c_done.load(),
              "4a: both waiters B and C blocked on eng_waiters");

        {
            std::lock_guard<std::mutex> lk(d.mu);
            d.record_post_stop = true;
            d.post_stop_ops = 0;
        }
        g_audio_gate.release_io();
        ta.join();
        tb.join();
        tc.join();

        check(b_done.load() && c_done.load(), "4a: both waiters woke after engine fault");
        check(ctx->faulted && ctx->eng_fault && !ctx->eng_active, "4a: program faulted cleanly");
        check(d.count(&TestDomain::post_stop_ops) == 0 &&
              d.count(&TestDomain::fpu_steps) == 0 &&
              d.count(&TestDomain::err_state_count) == 0,
              "4a: neither waiter attached or called the engine after waking on fault");
        check(c_ret == 0, "4a: child waiter did not execute FPU or return 42");
#if HAVE_ENG_WAIT_IDLE
        check(ctx->eng_waiters == nullptr && ctx->eng_caller == nullptr,
              "4a: eng_waiters drained and eng_caller cleared");
#endif
        destroy_ctx_clean(ctx);
    }

    /* Case 4b: Clean program stop (ctx->running = FALSE, !ctx->faulted) while root waits. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
        const UWORD fpu_prog[] = {0xF200, 0x0000, 0x4E71, 0x4E71};
        ULONG run_pc = write_words(ctx, nop_prog, 3);
        ULONG fpu_pc = write_words(ctx, fpu_prog, 4);

        HostTask task_a;
        reset_host_task(task_a);

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 14;
        g_audio_gate.arm();

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), "4b: Task A in Paula WaitIO");

        std::atomic<bool> root_done{false};
        WorkerThread troot([&] {
            tls_task = &main_host_task;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_r(ctx);
                setup_cpu_at(cpu_r, fpu_pc, ctx->stack_top - 0x400);
                cpu_r.engFallback();
                cpu_r.engDrop();
            }
            m68k_gil_release(ctx);
            root_done.store(true);
            std::lock_guard<std::mutex> elk(g_event_mu);
            g_event_cv.notify_all();
        });

        wait_blocked_or_done(main_host_task, root_done);
        check(is_task_waiting(main_host_task, SIGF_M68KEMU) && !root_done.load(),
              "4b: root waiter blocked on eng_waiters");

        /* Stop the program cleanly while root is waiting, then let Task A leave the engine. */
        HostTask task_stopper;
        reset_host_task(task_stopper);
        WorkerThread tstop([&] {
            tls_task = &task_stopper;
            m68k_gil_obtain(ctx);
            m68k_program_stop(ctx, FALSE);
            m68k_gil_release(ctx);
        });
        tstop.join();

        {
            std::lock_guard<std::mutex> lk(d.mu);
            d.record_post_stop = true;
            d.post_stop_ops = 0;
        }
        g_audio_gate.release_io();
        ta.join();
        troot.join();

        check(root_done.load(), "4b: root waiter woke after clean stop");
        check(!ctx->running && !ctx->faulted && !ctx->eng_fault,
              "4b: clean stop did not turn into a fault");
        check(d.count(&TestDomain::post_stop_ops) == 0 &&
              d.count(&TestDomain::fpu_steps) == 0 &&
              d.count(&TestDomain::err_state_count) == 0,
              "4b: root waiter did not attach or run FPU after clean stop");

        destroy_ctx_clean(ctx);
    }

    finish_group("group4 fault and stop");
}

/* ---- Group 5: FPU store to DMACON through Line-F step (ops->fpu_step) ----- */

static void group5_fpu_step_dmacon()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD fpu_prog[] = {0xF200, 0x0000, 0x4E71, 0x4E71};
    ULONG fpu_a_pc = write_words(ctx, fpu_prog, 4);
    ULONG fpu_c_pc = write_words(ctx, fpu_prog, 4);

    HostTask task_a, task_b, task_c;
    reset_host_task(task_a);
    reset_host_task(task_b);
    reset_host_task(task_c);

    /* Attach a spare CPU on Task B while idle so Task B can retire it during A's fpu_step(). */
    std::unique_ptr<AROSMoira> spare_b;
    WorkerThread tb_init([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        spare_b = std::make_unique<AROSMoira>(ctx);
        setup_cpu_at(*spare_b, fpu_c_pc, ctx->stack_top - 0x400);
        check(spare_b->engAttach(), "5: spare_b attached before fpu_step");
        m68k_gil_release(ctx);
    });
    tb_init.join();

    /* Configure Task A's fpu_step() to write DMACON (0x0001 -> paula_stop -> paula_control(CMD_FLUSH)). */
    d.mmio_fpu_pc = fpu_a_pc;
    d.mmio_fpu_addr = 0xDFF096;
    d.mmio_fpu_val = 0x0001;
    g_audio_gate.arm();

    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_a(ctx);
            setup_cpu_at(cpu_a, fpu_a_pc, ctx->stack_top - 0x200);
            cpu_a.engFallback();
            cpu_a.engDrop();
        }
        m68k_gil_release(ctx);
    });
    check(g_audio_gate.wait_for_entry(), "5: Task A fpu_step() DMACON write reached Paula WaitIO");

    check(d.saw_active_in_fpu_step, "5: ctx->eng_active was TRUE inside ops->fpu_step()");
    check(d.saw_caller_in_fpu_step, "5: ctx->eng_caller was Task A inside ops->fpu_step()");

    /* While Task A is parked in WaitIO inside fpu_step(), Task B retires spare_b and requests invalidate. */
    ULONG destroy_before = 0, inv_before = 0;
    {
        std::lock_guard<std::mutex> lk(d.mu);
        destroy_before = d.destroyed_cpus;
        inv_before = d.invalidations;
    }

    WorkerThread tb([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        spare_b->engDrop();
        spare_b.reset();
        m68k_engine_invalidate(ctx);
        check(ctx->eng_retired != nullptr, "5: engDrop deferred cpu_destroy onto ctx->eng_retired");
        check(ctx->eng_invalidate_pending != FALSE, "5: invalidate deferred onto ctx->eng_invalidate_pending");
        m68k_gil_release(ctx);
    });
    tb.join();

    check(d.count(&TestDomain::destroyed_cpus) == destroy_before &&
          d.count(&TestDomain::invalidations) == inv_before,
          "5: neither cpu_destroy nor invalidate ran while fpu_step() was active");

    /* Task C tries a peer Line-F step while Task A is still in fpu_step() -> must wait. */
    std::atomic<bool> c_done{false};
    WorkerThread tc([&] {
        tls_task = &task_c;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_c(ctx);
            setup_cpu_at(cpu_c, fpu_c_pc, ctx->stack_top - 0x600);
            cpu_c.engFallback();
            cpu_c.engDrop();
        }
        m68k_gil_release(ctx);
        c_done.store(true);
        std::lock_guard<std::mutex> elk(g_event_mu);
        g_event_cv.notify_all();
    });

    wait_blocked_or_done(task_c, c_done);
    check(is_task_waiting(task_c, SIGF_M68KEMU) && !c_done.load(),
          "5: peer Task C blocked while Task A was inside fpu_step() DMACON write");

    g_audio_gate.release_io();
    ta.join();
    tc.join();

    check(!ctx->faulted && !ctx->eng_fault && d.err_state_count == 0,
          "5: fpu_step() DMACON write and peer completed with zero fault and zero ERR_STATE");
    check(ctx->eng_retired == nullptr && !ctx->eng_invalidate_pending && !ctx->eng_active,
          "5: engLeave() drained eng_retired and flushed eng_invalidate_pending");
    check(d.count(&TestDomain::destroyed_cpus) > destroy_before &&
          d.count(&TestDomain::invalidations) == inv_before + 1 &&
          d.count(&TestDomain::fpu_steps) == 2,
          "5: retired CPU destroyed, invalidation flushed, and peer fpu_step() completed");

    /* Verify exact cleanup order in event log: fpu_step:leave -> cpu_destroy -> invalidate -> next op. */
    size_t idx_leave = SIZE_MAX, idx_destroy = SIZE_MAX, idx_inv = SIZE_MAX, idx_next = SIZE_MAX;
    for (size_t i = 0; i < d.events.size(); i++)
    {
        if (idx_leave == SIZE_MAX && d.events[i] == "fpu_step:leave")
            idx_leave = i;
        else if (idx_leave != SIZE_MAX && idx_destroy == SIZE_MAX && d.events[i] == "cpu_destroy")
            idx_destroy = i;
        else if (idx_destroy != SIZE_MAX && idx_inv == SIZE_MAX && d.events[i] == "invalidate")
            idx_inv = i;
        else if (idx_inv != SIZE_MAX && idx_next == SIZE_MAX && d.events[i] == "fpu_step:enter")
            idx_next = i;
    }
    check(idx_leave < idx_destroy && idx_destroy < idx_inv && idx_inv < idx_next,
          "5: engLeave() order verified (fpu_step:leave -> cpu_destroy -> invalidate -> woken peer)");

    destroy_ctx_clean(ctx);
    finish_group("group5 fpu_step dmacon");
}

/* ---- Group 5b: Interrupts held until the engine call leaves --------------- */

static void group5b_deferred_interrupts()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);
    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    const UWORD server[] = {0x5291, 0x7000, 0x4E75}; /* ADDQ.L #1,(A1); MOVEQ #0,D0; RTS */
    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG handler = write_words(ctx, server, 3);
    ULONG irq_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG cause_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG irq = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    ULONG softint = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    m68k_write32(ctx, irq + IRQ_IS_DATA, irq_count);
    m68k_write32(ctx, irq + IRQ_IS_CODE, handler);
    m68k_write32(ctx, softint + IRQ_IS_DATA, cause_count);
    m68k_write32(ctx, softint + IRQ_IS_CODE, handler);
    ctx->low_guard = FALSE;
    install_chipset_irq(ctx);
    ctx->low_guard = TRUE;
    m68k_chipset_add_int_server(ctx, INTB_VERTB, irq);
    m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_VERTB);

    HostTask task_a, task_b, task_c;
    /* The CPUs that will be suspended callers have their engine CPUs, made
       while the engine is idle, as every CPU that runs with the engine. */
    std::unique_ptr<AROSMoira> cpu_b, cpu_c;
    WorkerThread tb_setup([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        cpu_b = std::make_unique<AROSMoira>(ctx);
        setup_cpu_at(*cpu_b, run_pc, ctx->stack_top - 0x400);
        check(cpu_b->engAttach(), "5b: CPU of the waiting task attached");
        m68k_gil_release(ctx);
    });
    tb_setup.join();
    WorkerThread tc_setup([&] {
        tls_task = &task_c;
        m68k_gil_obtain(ctx);
        cpu_c = std::make_unique<AROSMoira>(ctx);
        setup_cpu_at(*cpu_c, run_pc, ctx->stack_top - 0x600, 0x2700);
        check(cpu_c->engAttach(), "5b: CPU of the Cause caller attached");
        m68k_gil_release(ctx);
    });
    tc_setup.join();
    d.mmio_run_pc = run_pc + 2;
    d.mmio_run_addr = 0xDFF0A8;
    d.mmio_run_val = 32;
    g_audio_gate.arm();
    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu(ctx);
            setup_cpu_at(cpu, run_pc, ctx->stack_top - 0x200);
            run_mmio_slice(cpu, run_pc);
        }
        m68k_gil_release(ctx);
    });
    check(g_audio_gate.wait_for_entry(), "5b: engine call reached Paula WaitIO");

    constexpr ULONG app_signal = 1UL << 16;
    std::atomic<bool> b_done{false};
    ULONG received = 0;
    WorkerThread tb([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        AROSMoira &cpu = *cpu_b;
        cpu.ts->cur_cpu = &cpu;
        received = m68k_wait_sigs(ctx, app_signal);
        cpu.ts->cur_cpu = nullptr;
        cpu_b.reset();
        m68k_gil_release(ctx);
        b_done.store(true);
        std::lock_guard<std::mutex> lk(g_event_mu);
        g_event_cv.notify_all();
    });
    auto wait_count = [&] {
        std::lock_guard<std::mutex> lk(task_b.mu);
        return task_b.wait_count;
    };
    wait_blocked_or_done(task_b, b_done, 1, app_signal);
    check(is_task_waiting(task_b, app_signal), "5b: guest Wait parked before VBL");
    unsigned first_wait = wait_count();

    m68k_gil_obtain(ctx);
    m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_VERTB);
    {
        struct SampledIRQCPU : AROSMoira
        {
            using AROSMoira::AROSMoira;
            using AROSMoira::reg;
        } cpu(ctx);
        setup_cpu_at(cpu, run_pc, ctx->stack_top - 0x600);
        cpu.setIPL(3);
        cpu.reg.ipl = 3;
        check(!cpu.pollChipsetIRQ(false) && !cpu.getIPL() && !cpu.reg.ipl,
              "5b: running CPU drops the sampled IPL and defers the pending level");
    }
    m68k_gil_release(ctx);

    wait_blocked_or_done(task_b, b_done, first_wait + 1, app_signal);
    check(is_task_waiting(task_b, app_signal, first_wait + 1),
          "5b: guest Wait woke for VBL and parked again");
    unsigned deferred_wait = wait_count();

    std::atomic<bool> cause_done{false};
    WorkerThread tc([&] {
        tls_task = &task_c;
        m68k_gil_obtain(ctx);
        AROSMoira &cpu = *cpu_c;
        cpu.setA(1, softint);
        engine_busy_thunk_Cause(ctx, &cpu);
        cpu_c.reset();
        m68k_gil_release(ctx);
        cause_done.store(true);
        std::lock_guard<std::mutex> lk(g_event_mu);
        g_event_cv.notify_all();
    });
    wait_blocked_or_done(task_c, cause_done);
    m68k_gil_obtain(ctx);
    check(g_audio_gate.held() && (ctx->chipset.intreq & INTF_VERTB) &&
          !ctx->chipset.irq_active && m68k_read32(ctx, irq_count) == 0,
          "5b: VBL stayed pending without starting an interrupt server");
    check(!cause_done.load() && m68k_read32(ctx, cause_count) == 0,
          "5b: Cause stayed in its thunk without running the software interrupt");
    m68k_gil_release(ctx);

    g_audio_gate.release_io();
    ta.join();
    tc.join();
    wait_blocked_or_done(task_b, b_done, deferred_wait + 1, app_signal);
    m68k_gil_obtain(ctx);
    check(is_task_waiting(task_b, app_signal, deferred_wait + 1) &&
          m68k_read32(ctx, irq_count) == 1 && !(ctx->chipset.intreq & INTF_VERTB),
          "5b: engine exit woke guest Wait, which ran and acknowledged VBL once");
    check(m68k_read32(ctx, cause_count) == 1 && !ctx->faulted,
          "5b: Cause ran its software interrupt once after engine exit");
    m68k_gil_release(ctx);
    engine_busy_signal(&task_b.task, app_signal);
    tb.join();
    check(received == app_signal, "5b: guest Wait returned the requested signal");
    destroy_ctx_clean(ctx);
    finish_group("group5b deferred interrupts");
}

/* ---- Group 5c: An interrupt level in service belongs to its task ----------- */

class SampledIrqCPU : public AROSMoira
{
public:
    using AROSMoira::AROSMoira;
    UBYTE sampled_ipl() const { return reg.ipl; }
};

static void group5c_irq_owner_yield()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG dummy_code = write_words(ctx, nop_prog, 1);
    ULONG dummy_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    ULONG second_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    m68k_write32(ctx, dummy_is + IRQ_IS_CODE, dummy_code);
    m68k_write32(ctx, second_is + IRQ_IS_CODE, dummy_code);

    HostTask task_a, task_b, task_c;
    reset_host_task(task_a);
    reset_host_task(task_b);
    reset_host_task(task_c);

    /* Task B enters a real level-3 VBL dispatch via m68k_chipset_irq_start()
       and then gives up the GIL (as in a fallback wait or paula_wait_idle()). */
    WorkerThread tb_start([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        m68k_chipset_add_int_server(ctx, INTB_VERTB, dummy_is);
        m68k_chipset_add_int_server(ctx, INTB_VERTB, second_is);
        ctx->chipset.intena |= INTF_SETCLR | INTF_INTEN | INTF_VERTB;
        ctx->chipset.intreq |= INTF_VERTB;
        m68k_chipset_irq_start(ctx, 3);
        M68KIrqCall call;
        check(m68k_chipset_irq_next(ctx, 3, 0, &call) && ctx->chipset.irq[3].next &&
              ctx->chipset.irq[3].owner == &task_b.task,
              "5c: task B entered a level 3 server with another server queued");
        m68k_gil_release(ctx);
    });
    tb_start.join();

    /* Task A can yield while task B handles the level. It cannot start or
       advance that dispatch. */
    std::atomic<bool> a_ready{false}, c_done{false}, c_ran_during_yield{false};
    bool a_poll_pending = true, c_queued = false;
    UBYTE a_poll_lvl = 99;
    WorkerThread ta1([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            SampledIrqCPU cpu_a(ctx);
            setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200, 0x2300);
            cpu_a.setIPL(3);
            cpu_a.execute();
            bool sampled = cpu_a.sampled_ipl() == 3;
            cpu_a.setSR(0x2000);
            ctx->chipset.intreq |= INTF_VERTB;
            a_poll_lvl = m68k_chipset_poll_irq(ctx, FALSE, 0);
            a_poll_pending = cpu_a.pollChipsetIRQ(false);
            check(sampled && cpu_a.getIPL() == 0 && cpu_a.sampled_ipl() == 0,
                  "5c: a poll blocked by the in-service level clears the sampled level");

            UWORD requests = ctx->chipset.intreq;
            ctx->chipset.intreq = 0;
            cpu_a.engSetPC(run_pc);
            cpu_a.setSR(0x2300);
            cpu_a.setIPL(3);
            cpu_a.execute();
            sampled = cpu_a.sampled_ipl() == 3;
            check(sampled && !cpu_a.pollChipsetIRQ(false) && cpu_a.getIPL() == 0 && cpu_a.sampled_ipl() == 0,
                  "5c: a poll with no requests clears the sampled level on the fast path");
            ctx->chipset.intreq = requests;

            const auto &irq = ctx->chipset.irq[3];
            const auto saved = irq;
            UWORD cia_requests = ctx->chipset.cia_requests;
            auto dispatch_unchanged = [&] {
                return (ctx->chipset.irq_active & (1U << 3)) && irq.owner == saved.owner &&
                       irq.next == saved.next && irq.mask == saved.mask &&
                       irq.pending == saved.pending && irq.shared == saved.shared &&
                       irq.cia == saved.cia && irq.cia_pending == saved.cia_pending &&
                       ctx->chipset.intreq == requests && ctx->chipset.cia_requests == cia_requests;
            };
            cpu_a.engSetPC(M68KEMU_IRQ_STUB);
            cpu_a.didJumpToVector(27, M68KEMU_IRQ_STUB);
            check(cpu_a.getPC0() == M68KEMU_RTE_ADDR && dispatch_unchanged(),
                  "5c: an in-service autovector returns through RTE without replacing the dispatch");

            cpu_a.setSR(0x2300);
            for (ULONG stub : {M68KEMU_IRQ_FIRST, M68KEMU_IRQ_RETURN})
            {
                cpu_a.engSetPC(stub);
                cpu_a.stepChipsetIRQ();
                check(cpu_a.getPC0() == M68KEMU_IRQ_EXIT && dispatch_unchanged(),
                      stub == M68KEMU_IRQ_FIRST ? "5c: a foreign IRQ_FIRST leaves the dispatch alone" :
                                                "5c: a foreign IRQ_RETURN leaves the dispatch alone");
            }

            ctx->chipset.intena |= INTF_PORTS;
            ctx->chipset.intreq |= INTF_PORTS;
            check(m68k_chipset_poll_irq(ctx, FALSE, 0) == 0,
                  "5c: a lower request stays pending behind the in-service level");
            publish_checkpoint(a_ready);
            wait_for_checkpoint([&] { return c_done.load() || is_task_waiting(task_c, SIGF_M68KEMU); });
            c_queued = is_task_waiting(task_c, SIGF_M68KEMU);
            m68k_gil_yield(ctx);
            c_ran_during_yield.store(c_done.load());
            cpu_a.engDrop();
        }
        m68k_gil_release(ctx);
    });
    wait_for_checkpoint([&] { return a_ready.load(); });
    WorkerThread tc1([&] {
        tls_task = &task_c;
        m68k_gil_obtain(ctx);
        publish_checkpoint(c_done);
        m68k_gil_release(ctx);
    });
    ta1.join();
    tc1.join();

    check(a_poll_lvl == 0, "5c: the in-service mask prevents overlapping level 3 dispatch on task A");
    check(!a_poll_pending, "5c: task A reports no interrupt work while task B owns the level");
    check(c_queued && c_ran_during_yield.load(), "5c: task A yielded to queued task C");

    /* Task A can drop the lock for audio I/O while task B owns level 3. */
    g_audio_gate.arm(true);
    WorkerThread ta2([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        m68k_chipset_write16(ctx, 0x0A8, 28);
        m68k_gil_release(ctx);
        g_audio_gate.finish();
    });
    check(g_audio_gate.wait_for_entry_or_finish(), "5c: non-owner Task A reached Paula WaitIO");
    bool gil_free_in_paula = (__atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == nullptr);
    g_audio_gate.release_io();
    ta2.join();
    check(gil_free_in_paula, "5c: paula_drop_gil() released GIL on non-owner Task A despite Task B's level-3 IRQ");

    /* Task B sees work in service and keeps the lock during a yield or audio wait. */
    std::atomic<bool> b_ready{false}, c2_done{false}, c2_ran_during_b_yield{false};
    bool b_poll_pending = false, c2_queued = false;
    bool b_kept_gil_in_paula = false;
    unsigned c_waits_before = 0;
    {
        std::lock_guard<std::mutex> lk(task_c.mu);
        c_waits_before = task_c.wait_count;
    }
    WorkerThread tb_check([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_b(ctx);
            setup_cpu_at(cpu_b, run_pc, ctx->stack_top - 0x400);
            b_poll_pending = cpu_b.pollChipsetIRQ(false);
            publish_checkpoint(b_ready);
            wait_for_checkpoint([&] {
                return c2_done.load() || is_task_waiting(task_c, SIGF_M68KEMU, c_waits_before + 1);
            });
            c2_queued = is_task_waiting(task_c, SIGF_M68KEMU, c_waits_before + 1);
            m68k_gil_yield(ctx);
            c2_ran_during_b_yield.store(c2_done.load());
            cpu_b.engDrop();
        }
        m68k_gil_release(ctx);
    });
    wait_for_checkpoint([&] { return b_ready.load(); });
    WorkerThread tc2([&] {
        tls_task = &task_c;
        m68k_gil_obtain(ctx);
        publish_checkpoint(c2_done);
        m68k_gil_release(ctx);
    });
    tb_check.join();
    tc2.join();

    g_audio_gate.arm(true);
    WorkerThread tb_paula([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        m68k_chipset_write16(ctx, 0x0A8, 34);
        /* Drain level-3 dispatch cleanly before teardown. */
        struct M68KIrqCall call;
        while (m68k_chipset_irq_next(ctx, 3, 1, &call))
            ;
        m68k_gil_release(ctx);
        g_audio_gate.finish();
    });
    check(g_audio_gate.wait_for_entry_or_finish(), "5c: owner Task B reached Paula WaitIO");
    b_kept_gil_in_paula = (__atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == &task_b.task);
    g_audio_gate.release_io();
    tb_paula.join();

    check(b_poll_pending, "5c: owner Task B still sees active level-3 in pollChipsetIRQ()");
    check(c2_queued && !c2_ran_during_b_yield.load(), "5c: owner task B kept the lock with task C queued");
    check(b_kept_gil_in_paula, "5c: owner Task B still keeps GIL across Paula WaitIO");
    check(!ctx->chipset.irq_active && !ctx->chipset.irq[3].owner,
          "5c: draining level 3 clears both the in-service bit and the owner");
    m68k_gil_obtain(ctx);
    {
        AROSMoira cpu(ctx);
        setup_cpu_at(cpu, run_pc, ctx->stack_top - 0x200);
        check(cpu.pollChipsetIRQ(false) && cpu.getIPL() == 2,
              "5c: the next poll reports the lower request once level 3 drains");
    }
    m68k_gil_release(ctx);

    destroy_ctx_clean(ctx);
    finish_group("group5c irq owner isolation");
}

/* ---- Group 5d: The lock goes to the engine waiters in arrival order ------- */

static IPTR handoff_callback_thunk(M68KEmuContext *ctx, void *cpu)
{
    auto *d = reinterpret_cast<TestDomain *>(ctx->eng_domain);
    ULONG regs[15] = {};
    ULONG result = M68KEmu_Call68k(ctx, cpu, M68KEmu_GetA(cpu, 1), regs);
    bool request_on_entry = ctx->eng_yield_needed;
    ULONG follow_up = M68KEmu_Call68k(ctx, cpu, M68KEmu_GetA(cpu, 2), regs);
    d->callback_kept_yield_request = request_on_entry && follow_up == 43 && ctx->eng_yield_needed &&
        __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == FindTask(NULL);
    d->callback_returned = true;
    return result;
}

static void group5d_eng_waiter_handoff()
{
    enum class Caller { Slice, LineF, Callback };
    for (Caller caller : {Caller::Slice, Caller::LineF, Caller::Callback})
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        const UWORD run_prog[] = {0x4E71, 0x4E71, 0x702A, 0x4E75};  /* NOPs, MOVEQ #42, RTS */
        const UWORD fpu_prog[] = {0xF200, 0x0000, 0x4E71};
        const UWORD line_f_prog[] = {0xF200, 0x0000, 0x4E71, 0x4E71, 0x702A, 0x4E75};
        const UWORD call_prog[] = {0x4E90, 0x4E71, 0x4E71, 0x4E71, 0x4E75};  /* JSR (A0), NOPs, RTS */
        const UWORD thunk_code[] = {0xA000, 0x0000, 0x0000, 0x0000};
        const UWORD peer_prog[] = {0x4E71, 0x4E71, 0x4E71, 0x702B, 0x4E75};
        const M68KThunkEntry thunks[] = {{6, handoff_callback_thunk}};
        ULONG run_pc = write_words(ctx, run_prog, 4);
        ULONG fpu_pc = write_words(ctx, fpu_prog, 3);
        ULONG line_f_pc = write_words(ctx, line_f_prog, 6);
        ULONG call_pc = write_words(ctx, call_prog, 5);
        ULONG thunk_pc = write_words(ctx, thunk_code, 4);
        ULONG peer_pc = write_words(ctx, peer_prog, 5);
        ULONG caller_pc = run_pc;
        ULONG regs_a[15] = {};

        ctx->num_libs = 1;
        ctx->libs[0].jt_start = thunk_pc;
        ctx->libs[0].m68k_addr = thunk_pc + 6;
        ctx->libs[0].thunks = thunks;
        ctx->libs[0].num_thunks = 1;
        regs_a[8] = thunk_pc;
        regs_a[9] = line_f_pc;
        regs_a[10] = peer_pc;

        HostTask task_a, task_b, task_c;
        reset_host_task(task_a);
        reset_host_task(task_b);
        reset_host_task(task_c);

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 20;
        d.mmio_run_repeat = 15;
        if (caller != Caller::Slice)
        {
            d.mmio_fpu_pc = line_f_pc;
            d.mmio_fpu_addr = 0xDFF0A8;
            d.mmio_fpu_val = 19;
            if (caller == Caller::LineF)
            {
                caller_pc = line_f_pc;
                d.mmio_run_pc = line_f_pc + 6;
            }
            else
            {
                caller_pc = call_pc;
                d.mmio_run_pc = call_pc + 6;
            }
        }
        g_audio_gate.arm(true);

        int order_seq = 0, b_seq = 0, c_seq = 0;
        ULONG a_result = 0, b_result = 0;
        ULONG b_mmio_runs = 0, c_mmio_runs = 0;
        bool b_saw_callback_return = false, c_saw_callback_return = false;
        bool b_kept_turn = false;

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            a_result = M68KEmu_RunTask(ctx, caller_pc, ctx->stack_top - 0x200, regs_a);
            m68k_gil_release(ctx);
            g_audio_gate.finish();
        });
        check(g_audio_gate.wait_for_entry_or_finish(), "5d: task A reached the scripted Paula wait");

        std::atomic<bool> b_done{false}, c_done{false};
        WorkerThread tb([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_b(ctx);
                setup_cpu_at(cpu_b, fpu_pc, ctx->stack_top - 0x400);
                cpu_b.engFallback();
                b_mmio_runs = d.mmio_runs;
                b_saw_callback_return = d.callback_returned;
                b_seq = ++order_seq;
                cpu_b.engDrop();
            }
            ULONG regs[15] = {};
            b_result = M68KEmu_RunTask(ctx, peer_pc, ctx->stack_top - 0x400, regs);
            b_kept_turn = c_seq == 0;
            m68k_gil_release(ctx);
            publish_checkpoint(b_done);
        });
        wait_for_checkpoint([&] { return b_done.load() || is_task_waiting(task_b, SIGF_M68KEMU); });
        check(is_task_waiting(task_b, SIGF_M68KEMU) && !b_done.load(),
              "5d: Task B (FPU) queued first on eng_waiters");

        WorkerThread tc([&] {
            tls_task = &task_c;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_c(ctx);
                setup_cpu_at(cpu_c, fpu_pc, ctx->stack_top - 0x600);
                engine_busy_thunk_Forbid(ctx, &cpu_c);
                c_mmio_runs = d.mmio_runs;
                c_saw_callback_return = d.callback_returned;
                c_seq = ++order_seq;
                engine_busy_thunk_Permit(ctx, &cpu_c);
                cpu_c.engDrop();
            }
            m68k_gil_release(ctx);
            publish_checkpoint(c_done);
        });
        wait_for_checkpoint([&] { return c_done.load() || is_task_waiting(task_c, SIGF_M68KEMU); });
        check(is_task_waiting(task_c, SIGF_M68KEMU) && !c_done.load(),
              "5d: Task C (Forbid) queued second on eng_waiters");

        g_audio_gate.release_io();
        ta.join();
        tb.join();
        tc.join();

        check(a_result == 42 && !ctx->faulted && !ctx->eng_fault && d.err_state_count == 0,
              "5d: the caller returned and both peers finished without an engine fault");
        check(d.count(&TestDomain::mmio_runs) == 16 &&
              d.count(&TestDomain::fpu_steps) == (caller == Caller::Slice ? 1U : 2U),
              "5d: the engine ran all 16 MMIO slices and the expected Line-F steps");
        check(b_mmio_runs == (caller == Caller::Slice ? 1U : 0U) && c_mmio_runs == b_mmio_runs,
              "5d: the outer loop handed off at its first boundary before the next MMIO slice");
        check(b_seq == 1 && c_seq == 2 && b_result == 43 && b_kept_turn,
              "5d: the waiters ran in arrival order and the first ran its program to the end first");
        if (caller != Caller::Slice)
            check(d.saw_active_in_fpu_step && d.saw_caller_in_fpu_step,
                  "5d: the caller did the blocking write in its Line-F step");
        if (caller == Caller::Callback)
            check(d.callback_kept_yield_request && b_saw_callback_return && c_saw_callback_return,
                  "5d: both callbacks finished with the request set before either waiter ran");

        destroy_ctx_clean(ctx);
    }

    /* A Line-F wait saves and restores a nested lock and both guest counts. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
        const UWORD fpu_prog[] = {0xF200, 0x0000, 0x4E71};
        ULONG run_pc = write_words(ctx, nop_prog, 3);
        ULONG fpu_pc = write_words(ctx, fpu_prog, 3);

        HostTask task_a, task_b;
        reset_host_task(task_a);
        reset_host_task(task_b);

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 26;
        g_audio_gate.arm(true);

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
            g_audio_gate.finish();
        });
        check(g_audio_gate.wait_for_entry_or_finish(), "5d-depth: task A parked in Paula WaitIO");

        std::atomic<bool> b_done{false};
        ULONG depth_after = 0;
        LONG forbid_after = -1, disable_after = -1, ts_forbid_after = -1, ts_disable_after = -1;
        UBYTE idnest_after = 0, tdnest_after = 0;
        bool published_b = false;
        WorkerThread tb([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            m68k_gil_obtain(ctx); /* nested depth == 2 */
            auto *ts_b = m68k_ts(ctx);
            /* Seed two levels each of Forbid and Disable. Disable counts as both internally. */
            ctx->forbid = 4;
            ctx->disable = 2;
            m68k_nest_counts(ctx);
            {
                AROSMoira cpu_b(ctx);
                setup_cpu_at(cpu_b, fpu_pc, ctx->stack_top - 0x400);
                cpu_b.engFallback();
                depth_after = ctx->gil.depth;
                forbid_after = ctx->forbid;
                disable_after = ctx->disable;
                ts_forbid_after = ts_b->forbid;
                ts_disable_after = ts_b->disable;
                idnest_after = ctx->mem[ctx->m68k_sysbase + M68K_EXECBASE_IDNESTCNT];
                tdnest_after = ctx->mem[ctx->m68k_sysbase + M68K_EXECBASE_TDNESTCNT];
                published_b = ctx->this_task == &task_b.task;
                engine_busy_thunk_Enable(ctx, &cpu_b);
                engine_busy_thunk_Enable(ctx, &cpu_b);
                engine_busy_thunk_Permit(ctx, &cpu_b);
                engine_busy_thunk_Permit(ctx, &cpu_b);
                cpu_b.engDrop();
            }
            m68k_gil_release(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(b_done);
        });
        wait_for_checkpoint([&] { return b_done.load() || is_task_waiting(task_b, SIGF_M68KEMU); });
        check(is_task_waiting(task_b, SIGF_M68KEMU) && !b_done.load(),
              "5d-depth: nested Task B blocked on eng_waiters");
        m68k_gil_obtain(ctx);
        const auto *parked = m68k_ts_find(ctx, &task_b.task);
        check(ctx->forbid == 0 && ctx->disable == 0 && parked &&
              parked->forbid == 4 && parked->disable == 2,
              "5d-depth: both counts were saved in the parked task state");
        m68k_gil_release(ctx);

        g_audio_gate.release_io();
        ta.join();
        tb.join();

        check(depth_after == 2 && forbid_after == 4 && disable_after == 2 &&
              ts_forbid_after == 0 && ts_disable_after == 0 && !ctx->faulted && d.err_state_count == 0,
              "5d-depth: the waiter got back depth two and both counts and cleared its saved counts");
        check(published_b && idnest_after == 1 && tdnest_after == 1,
              "5d-depth: the waiter was published with both ExecBase nesting bytes restored");
        destroy_ctx_clean(ctx);
    }

    finish_group("group5d eng waiter handoff");
}

/* ---- Group 6: Integer callback while engine is out in Paula MMIO write ---- */

static void group6_int_callback()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    const UWORD int_cb[] = {0x704D, 0x4E75};     /* MOVEQ #77,D0; RTS */
    const UWORD fpu_cb[] = {0xF200, 0x0000, 0x702A, 0x4E75};
    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG int_pc = write_words(ctx, int_cb, 2);
    ULONG fpu_pc = write_words(ctx, fpu_cb, 4);

    HostTask task_a, task_b;
    reset_host_task(task_a);
    reset_host_task(task_b);

    /* Case 6a: fresh callback slot runs integer-only while Task A is in AUD0VOL WaitIO. */
    d.mmio_run_pc = run_pc + 2;
    d.mmio_run_addr = 0xDFF0A8;
    d.mmio_run_val = 32;
    g_audio_gate.arm();

    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_a(ctx);
            setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
            run_mmio_slice(cpu_a, run_pc);
            cpu_a.engDrop();
        }
        m68k_gil_release(ctx);
    });

    check(g_audio_gate.wait_for_entry(), "6a: Task A reached Paula WaitIO with GIL released");
    check(ctx->eng_active != FALSE, "6a: ctx->eng_active set during run() MMIO wait");
    ULONG made_before = d.made;

    ULONG cb_ret = 0;
    WorkerThread tb([&] {
        tls_task = &task_b;
        m68k_gil_obtain(ctx);
        {
            AROSMoira outer_b(ctx);
            setup_cpu_at(outer_b, int_pc, ctx->stack_top - 0x400);
            ULONG regs[15] = {};
            cb_ret = M68KEmu_Call68k(ctx, &outer_b, int_pc, regs);
            outer_b.engDrop();
        }
        m68k_gil_release(ctx);
    });
    tb.join();

    /* Task B must finish BEFORE Task A's audio I/O is released, with zero attach attempts. */
    check(cb_ret == 77, "6a: integer callback completed at once with D0=77");
    check(d.count(&TestDomain::made) == made_before,
          "6a: integer callback made no cpu_create attempt");
    check(!ctx->eng_fault && !ctx->faulted, "6a: no fault during integer callback");
    check(d.err_state_count == 0, "6a: zero engine ERR_STATE calls");

    g_audio_gate.release_io();
    ta.join();

    /* Case 6b: reused nest_cpu[0] slot (previously used for FPU) invoked integer-only during eng_active. */
    if (!ctx->faulted)
    {
        WorkerThread tb_prime([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            ULONG regs[15] = {};
            ULONG r = M68KEmu_Call68k(ctx, nullptr, fpu_pc, regs);
            check(r == 42, "6b: primed callback slot with FPU call");
            m68k_gil_release(ctx);
        });
        tb_prime.join();

        ULONG steps_before = d.fpu_steps;
        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 40;
        g_audio_gate.arm();

        WorkerThread ta2([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });

        check(g_audio_gate.wait_for_entry(), "6b: Task A reached second Paula WaitIO");
        ULONG attempts_before = d.create_attempts, runs_before = d.runs;
        ULONG gets_before = d.state_gets, sets_before = d.state_sets;
        ULONG cb_ret2 = 0;
        bool returned_while_held = false;
        WorkerThread tb2([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            ULONG regs[15] = {};
            cb_ret2 = M68KEmu_Call68k(ctx, nullptr, int_pc, regs);
            returned_while_held = g_audio_gate.held();
            m68k_gil_release(ctx);
        });
        tb2.join();
        check(cb_ret2 == 77 && returned_while_held,
              "6b: reused slot integer callback returned 77 while audio was held");
        check(d.count(&TestDomain::create_attempts) == attempts_before &&
              d.count(&TestDomain::fpu_steps) == steps_before &&
              d.count(&TestDomain::runs) == runs_before &&
              d.count(&TestDomain::state_gets) == gets_before &&
              d.count(&TestDomain::state_sets) == sets_before,
              "6b: reused slot integer callback made no engine calls");
        check(d.err_state_count == 0 && !ctx->faulted, "6b: zero ERR_STATE and no fault");

        g_audio_gate.release_io();
        ta2.join();
    }

    destroy_ctx_clean(ctx);
    finish_group("group6 integer callback");
}

/* ---- Group 7: Child started while engine is out in Paula MMIO write ------- */

static std::atomic<bool> g_child_ran_int{false};

static IPTR child_marker_thunk(M68KEmuContext *, void *)
{
    g_child_ran_int.store(true);
    std::lock_guard<std::mutex> elk(g_event_mu);
    g_event_cv.notify_all();
    return 0;
}

static void group7_child_start()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    g_child_ran_int.store(false);
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    /* JSR (A0) [marker]; FPU; MOVEQ #55,D0; RTS */
    const UWORD child_prog[] = {0x4E90, 0xF200, 0x0000, 0x7037, 0x4E75};
    const UWORD thunk_code[] = {0xA000, 0x0000, 0x0000, 0x0000};
    const M68KThunkEntry thunks[] = {{6, child_marker_thunk}};

    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG child_pc = write_words(ctx, child_prog, 5);
    ULONG thunk_pc = write_words(ctx, thunk_code, 4);
    ULONG child_stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096;

    ctx->num_libs = 1;
    ctx->libs[0].jt_start = thunk_pc;
    ctx->libs[0].m68k_addr = thunk_pc + 6;
    ctx->libs[0].thunks = thunks;
    ctx->libs[0].num_thunks = 1;

    HostTask task_a, task_child;
    reset_host_task(task_a);
    reset_host_task(task_child);

    d.mmio_run_pc = run_pc + 2;
    d.mmio_run_addr = 0xDFF0A8;
    d.mmio_run_val = 28;
    g_audio_gate.arm();

    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu_a(ctx);
            setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
            run_mmio_slice(cpu_a, run_pc);
            cpu_a.engDrop();
        }
        m68k_gil_release(ctx);
    });
    check(g_audio_gate.wait_for_entry(), "7: Task A in Paula WaitIO");

    std::atomic<bool> child_done{false};
    ULONG child_ret = 0;
    WorkerThread tc([&] {
        tls_task = &task_child;
        m68k_gil_obtain(ctx);
        ULONG regs[15] = {};
        regs[8] = thunk_pc; /* A0 = marker thunk */
        child_ret = M68KEmu_RunTask(ctx, child_pc, child_stack, regs);
        m68k_gil_release(ctx);
        child_done.store(true);
        std::lock_guard<std::mutex> elk(g_event_mu);
        g_event_cv.notify_all();
    });

    wait_blocked_or_done(task_child, child_done);
    check(g_child_ran_int.load(), "7: child started and ran integer code while engine active");
    check(is_task_waiting(task_child, SIGF_M68KEMU) && !child_done.load(),
          "7: child blocked at its first FPU instruction");

    g_audio_gate.release_io();
    ta.join();
    tc.join();

    check(child_ret == 55 && !ctx->faulted && d.err_state_count == 0,
          "7: child completed FPU instruction and returned 55 without ERR_STATE");
    check(d.fp_log.size() == 1 && d.fp_log[0].fpsr == 0 &&
          d.fp_log[0].fpcr == 0 && d.fp_log[0].fp0 == UINT64_MAX &&
          d.fp_log[0].reset_bank && d.fp_log[0].null_frame,
          "7: child attached with fresh reset FPU state");

    destroy_ctx_clean(ctx);
    finish_group("group7 child start");
}

/* ---- Group 8: Reset on reuse and retry after an optional attach fails ----- */

static void group8_fpu_reset_and_retry()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);

    const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
    const UWORD thunk_code[] = {0xA000, 0x0000, 0x0000, 0x0000};
    const UWORD cause_prog[] = {0x4E90, 0x4E75}; /* JSR (A0); RTS */
    const UWORD fpu_prog[] = {0xF200, 0x0000, 0x702A, 0x4E75};
    /* Two NOPs give the integer path a slice before Cause, followed by FPU. */
    const UWORD retry_prog[] = {0x4E71, 0x4E71, 0x4E90, 0xF200, 0x0000, 0x7037, 0x4E75};
    const UWORD retry_cb[] = {0x4E71, 0x4E71, 0xF200, 0x0000, 0x702A, 0x4E75};
    const M68KThunkEntry thunks[] = {{6, engine_busy_thunk_Cause}};
    ULONG run_pc = write_words(ctx, nop_prog, 3);
    ULONG thunk_pc = write_words(ctx, thunk_code, 4);
    ULONG cause_pc = write_words(ctx, cause_prog, 2);
    ULONG fpu_pc = write_words(ctx, fpu_prog, 4);
    ULONG retry_pc = write_words(ctx, retry_prog, 7);
    ULONG retry_cb_pc = write_words(ctx, retry_cb, 6);
    ULONG interrupt = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    m68k_write32(ctx, interrupt + IRQ_IS_CODE, fpu_pc);
    ULONG child_stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096;
    ULONG regs[15] = {};
    regs[8] = thunk_pc;
    regs[9] = interrupt;

    ctx->num_libs = 1;
    ctx->libs[0].jt_start = thunk_pc;
    ctx->libs[0].m68k_addr = thunk_pc + 6;
    ctx->libs[0].thunks = thunks;
    ctx->libs[0].num_thunks = 1;

    HostTask task_a, task_child;
    ULONG old_id = 0;
    AROSMoira *slot = nullptr;
    WorkerThread prime([&] {
        tls_task = &task_child;
        m68k_gil_obtain(ctx);
        M68KEmu_RunTask(ctx, cause_pc, child_stack, regs);
        slot = static_cast<AROSMoira *>(m68k_ts(ctx)->nest_cpu[0]);
        if (slot && slot->eng_cpu)
        {
            auto *cpu = reinterpret_cast<TestCPU *>(slot->eng_cpu->cpu);
            old_id = cpu->id;
            cpu->fpu.fpcr = 0x30;
            cpu->fpu.fp_significand[0] = 0x800000000000BEEFULL;
        }
        m68k_gil_release(ctx);
    });
    prime.join();
    check(old_id && d.fp_log.size() == 1, "8a: child Cause primed an FPU callback slot");
    size_t before = d.fp_log.size();

    d.mmio_run_pc = run_pc + 2;
    d.mmio_run_addr = 0xDFF0A8;
    d.mmio_run_val = 32;
    g_audio_gate.arm();
    WorkerThread ta([&] {
        tls_task = &task_a;
        m68k_gil_obtain(ctx);
        {
            AROSMoira cpu(ctx);
            setup_cpu_at(cpu, run_pc, ctx->stack_top - 0x200);
            run_mmio_slice(cpu, run_pc);
        }
        m68k_gil_release(ctx);
    });
    check(g_audio_gate.wait_for_entry(), "8a: engine call reached Paula WaitIO");

    std::atomic<bool> exit_done{false};
    bool reused_slot = false;
    WorkerThread exit_run([&] {
        tls_task = &task_child;
        m68k_gil_obtain(ctx);
        /* Task teardown runs the exit routine on a fresh RunTask CPU. */
        M68KEmu_RunTask(ctx, cause_pc, child_stack, regs);
        reused_slot = slot && slot == m68k_ts(ctx)->nest_cpu[0];
        m68k_gil_release(ctx);
        exit_done.store(true);
        std::lock_guard<std::mutex> lk(g_event_mu);
        g_event_cv.notify_all();
    });
    wait_blocked_or_done(task_child, exit_done);
    check(is_task_waiting(task_child, SIGF_M68KEMU) && g_audio_gate.held(),
          "8a: exit routine reached Cause before it could attach");
    g_audio_gate.release_io();
    ta.join();
    exit_run.join();
    check(reused_slot && d.fp_log.size() == before + 1 &&
          d.fp_log.back().cpu_id != old_id && d.fp_log.back().pc == fpu_pc &&
          d.fp_log.back().reset_bank && d.fp_log.back().null_frame,
          "8a: reused slot started on a new CPU with reset registers and a null frame");

    m68k_gil_obtain(ctx);
    before = d.fp_log.size();
    ULONG attempts = d.create_attempts;
    d.fail_creates = 1;
    ULONG ret = M68KEmu_RunTask(ctx, retry_pc, child_stack, regs);
    check(d.count(&TestDomain::fail_creates) == 0 && d.fp_log.size() == before + 2 &&
          d.fp_log[before].pc == fpu_pc && d.fp_log[before].reset_bank &&
          d.fp_log[before].null_frame,
          "8b: callback of a caller with a failed attach got reset FPU state");
    check(ret == 55 && d.count(&TestDomain::create_attempts) == attempts + 3 &&
          d.fp_log.size() == before + 2 &&
          d.fp_log[before + 1].pc == retry_pc + 6 && d.fp_log[before + 1].reset_bank,
          "8c: caller retried create at its own FPU instruction and returned 55");

    before = d.fp_log.size();
    attempts = d.create_attempts;
    ULONG runs_before = d.runs;
    d.fail_creates = 1;
    {
        /* This same-task caller has no engine CPU. The callback must replace
           the slot's CPU, and its first optional create will fail. */
        AROSMoira outer(ctx);
        setup_cpu_at(outer, run_pc, child_stack);
        ret = M68KEmu_Call68k(ctx, &outer, retry_cb_pc, regs);
    }
    check(ret == 42 && d.count(&TestDomain::create_attempts) == attempts + 2 &&
          d.fp_log.size() == before + 1 &&
          d.fp_log.back().pc == retry_cb_pc + 4 && d.fp_log.back().reset_bank &&
          d.fp_log.back().null_frame && d.fp_log.back().runs == runs_before,
          "8d: callback retried its own failed create at its FPU instruction");

    /* The previous callback used this slot's FPU. With no caller, the next
       callback should import a cleared bank into the same engine CPU. */
    auto *main_slot = static_cast<AROSMoira *>(m68k_ts(ctx)->nest_cpu[0]);
    ULONG slot_id = main_slot && main_slot->eng_cpu
        ? reinterpret_cast<TestCPU *>(main_slot->eng_cpu->cpu)->id : 0;
    before = d.fp_log.size();
    attempts = d.create_attempts;
    ULONG sets_before = d.state_sets;
    ret = M68KEmu_Call68k(ctx, nullptr, fpu_pc, regs);
    check(ret == 42 && slot_id && d.count(&TestDomain::create_attempts) == attempts &&
          d.count(&TestDomain::state_sets) == sets_before + 1 &&
          d.fp_log.size() == before + 1 &&
          d.fp_log.back().cpu_id == slot_id && d.fp_log.back().pc == fpu_pc &&
          d.fp_log.back().cleared_bank && !d.fp_log.back().null_frame,
          "8e: callback without a same-task caller reused its CPU with a cleared FPU bank");
    m68k_gil_release(ctx);

    /* First entry on a task with an empty callback slot also imports the
       all-zero bank (idle frame, not reset NaN/null frame). */
    HostTask task_orphan;
    reset_host_task(task_orphan);
    ULONG orphan_ret = 0;
    before = d.fp_log.size();
    attempts = d.count(&TestDomain::create_attempts);
    sets_before = d.count(&TestDomain::state_sets);
    WorkerThread orphan_run([&] {
        tls_task = &task_orphan;
        m68k_gil_obtain(ctx);
        orphan_ret = M68KEmu_Call68k(ctx, nullptr, fpu_pc, regs);
        m68k_gil_release(ctx);
    });
    orphan_run.join();
    check(orphan_ret == 42 && d.count(&TestDomain::create_attempts) == attempts + 1 &&
          d.count(&TestDomain::state_sets) == sets_before + 1 &&
          d.fp_log.size() == before + 1 &&
          d.fp_log.back().pc == fpu_pc && d.fp_log.back().cleared_bank &&
          !d.fp_log.back().null_frame,
          "8f: first callback without a same-task caller also starts from a cleared FPU bank");

    check(!ctx->faulted && d.err_state_count == 0, "8: no fault or busy-engine calls");
    destroy_ctx_clean(ctx);
    finish_group("group8 FPU reset and retry");
}

/* ---- Group 9: Hardware IRQ abandoned by a task ending inside its handler -- */

struct IrqHandlerGate
{
    std::mutex mu;
    std::condition_variable cv;
    bool armed = false;
    bool entered = false;
    bool resume = false;

    void arm()
    {
        std::lock_guard<std::mutex> lk(mu);
        armed = true;
        entered = false;
        resume = false;
    }

    bool wait_entered()
    {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, std::chrono::milliseconds(1000), [&] { return entered; });
    }

    void release()
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            resume = true;
        }
        cv.notify_all();
    }

    void hold(struct M68KEmuContext *ctx)
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (!armed)
                return;
            armed = false;
            entered = true;
        }
        cv.notify_all();
        m68k_gil_release(ctx);
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait_for(lk, std::chrono::seconds(5), [&] { return resume; });
        }
        m68k_gil_obtain(ctx);
    }
};

static IrqHandlerGate g_irq_handler_gate;

#include "exit.inc"

static IPTR engine_busy_irq_gate_thunk(struct M68KEmuContext *ctx, void *)
{
    g_irq_handler_gate.hold(ctx);
    return 0;
}

static void group9_abandoned_irq_in_service()
{
    M68KEmuLibBase base = {};
    TestDomain d;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &d);
    ctx->low_guard = FALSE;
    install_chipset_irq(ctx);
    ctx->low_guard = TRUE;

    static const M68KThunkEntry dos_thunks[] = {
        {144, thunk_dos_Exit_m},
        {150, engine_busy_irq_gate_thunk}
    };
    ULONG dosbase = M68KEmu_SetupLibBase(ctx, 0, "dos.library", 160, dos_thunks, 2, nullptr, 0);
    assert(dosbase != 0);

    ULONG aud0_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG exit_on_aud0 = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG vbl_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG cia_a_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG cia_b_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    ULONG code = M68KEmu_HeapAlloc(ctx, 0x200, MEMF_CLEAR);
    assert(aud0_count && exit_on_aud0 && vbl_count && cia_a_count && cia_b_count && code);

    auto emit16 = [&](ULONG &p, UWORD w) { m68k_write16(ctx, p, w); p += 2; };
    auto emit32 = [&](ULONG &p, ULONG v) { emit16(p, UWORD(v >> 16)); emit16(p, UWORD(v)); };

    /* Child loop: MOVEQ #32,D7; loop: NOP; DBRA D7,loop; MOVEQ #-1,D0; RTS
       (takes pending hardware IRQ immediately, or exits cleanly if masked). */
    ULONG child_loop_pc = code;
    {
        ULONG p = child_loop_pc;
        emit16(p, 0x7E20);
        emit16(p, 0x4E71);
        emit16(p, 0x51CF); emit16(p, 0xFFFC);
        emit16(p, 0x70FF);
        emit16(p, 0x4E75);
    }
    /* Child exit routine: MOVEQ #99,D0; RTS */
    ULONG exitcode_pc = code + 0x10;
    {
        ULONG p = exitcode_pc;
        emit16(p, 0x7063);
        emit16(p, 0x4E75);
    }
    /* Level-4 AUD0 handler: increment aud0_count; if exit_on_aud0 != 0, clear it,
       call the optional handler gate (-150) and then dos/Exit(77); otherwise RTS. */
    ULONG aud0_code = code + 0x20;
    {
        ULONG p = aud0_code;
        emit16(p, 0x52B9); emit32(p, aud0_count);       /* ADDQ.L #1,(aud0_count).L */
        emit16(p, 0x4AB9); emit32(p, exit_on_aud0);     /* TST.L (exit_on_aud0).L */
        ULONG beq_at = p;
        emit16(p, 0x6700);                              /* BEQ.S done (patched below) */
        emit16(p, 0x42B9); emit32(p, exit_on_aud0);     /* CLR.L (exit_on_aud0).L */
        emit16(p, 0x2C7C); emit32(p, dosbase);          /* MOVEA.L #dosbase,A6 */
        emit16(p, 0x4EAE); emit16(p, 0xFF6A);           /* JSR -150(A6) irq_gate */
        emit16(p, 0x724D);                              /* MOVEQ #77,D1 */
        emit16(p, 0x4EAE); emit16(p, 0xFF70);           /* JSR -144(A6) Exit */
        ULONG done_at = p;
        emit16(p, 0x4E75);                              /* RTS */
        m68k_write16(ctx, beq_at, UWORD(0x6700u | ((done_at - (beq_at + 2)) & 0xFFu)));
    }
    /* Level-3 VERTB server: increment vbl_count; MOVEQ #0,D0 (Z=1); RTS. */
    ULONG vbl_code = code + 0x60;
    {
        ULONG p = vbl_code;
        emit16(p, 0x52B9); emit32(p, vbl_count);        /* ADDQ.L #1,(vbl_count).L */
        emit16(p, 0x7000);                              /* MOVEQ #0,D0 */
        emit16(p, 0x4E75);                              /* RTS */
    }
    /* CIA-A Timer A (bit 0) handler: increment cia_a_count; optional gate; dos/Exit(55). */
    ULONG cia_a_code = code + 0x80;
    {
        ULONG p = cia_a_code;
        emit16(p, 0x52B9); emit32(p, cia_a_count);      /* ADDQ.L #1,(cia_a_count).L */
        emit16(p, 0x2C7C); emit32(p, dosbase);          /* MOVEA.L #dosbase,A6 */
        emit16(p, 0x4EAE); emit16(p, 0xFF6A);           /* JSR -150(A6) irq_gate */
        emit16(p, 0x7237);                              /* MOVEQ #55,D1 */
        emit16(p, 0x4EAE); emit16(p, 0xFF70);           /* JSR -144(A6) Exit */
        emit16(p, 0x4E75);                              /* RTS */
    }
    /* CIA-A Timer B (bit 1) handler: increment cia_b_count; RTS. */
    ULONG cia_b_code = code + 0xB0;
    {
        ULONG p = cia_b_code;
        emit16(p, 0x52B9); emit32(p, cia_b_count);      /* ADDQ.L #1,(cia_b_count).L */
        emit16(p, 0x4E75);                              /* RTS */
    }

    ULONG aud0_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    ULONG vbl_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    ULONG cia_a_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    ULONG cia_b_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
    m68k_write32(ctx, aud0_is + IRQ_IS_CODE, aud0_code);
    m68k_write32(ctx, vbl_is + IRQ_IS_CODE, vbl_code);
    m68k_write32(ctx, cia_a_is + IRQ_IS_CODE, cia_a_code);
    m68k_write32(ctx, cia_b_is + IRQ_IS_CODE, cia_b_code);

    m68k_gil_obtain(ctx);
    m68k_chipset_set_int_vector(ctx, INTB_AUD0, aud0_is);
    m68k_chipset_add_int_server(ctx, INTB_VERTB, vbl_is);
    m68k_chipset_write16(ctx, 0x09C, 0x7FFF);
    m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_AUD0 | INTF_VERTB);
    m68k_gil_release(ctx);

    auto reset_leftover_irq = [&] {
        m68k_gil_obtain(ctx);
        if (ctx->chipset.irq_active)
        {
            ctx->chipset.irq_active = 0;
            for (unsigned lvl = 1; lvl <= M68KEMU_IRQ_LEVELS; lvl++)
                ctx->chipset.irq[lvl] = {};
            ctx->chipset.cia[0].icr_running = 0;
            ctx->chipset.cia[1].icr_running = 0;
        }
        m68k_gil_release(ctx);
    };

    /* Case 9a: Child calls Exit() inside a level-4 AUD0 handler while a peer sleeps
       in Wait() with level-3 VERTB pending. Peer enters Wait() only after child owns
       level 4, so waking peer depends solely on m68k_chipset_irq_task_drop(). Cleanup
       must happen when M68KEmu_RunTask() leaves (before ch->exitcode and m68k_ts_drop()),
       unmasking both lower (L3) and same (L4) levels and waking the sleeping peer. */
    {
        HostTask peer, child;
        reset_host_task(peer);
        reset_host_task(child);
        const ULONG app_sig = 1u << 16;
        std::atomic<bool> peer_done{false};
        ULONG peer_got = 0;

        g_irq_handler_gate.arm();
        ULONG child_rc = 0, exit_rc = 0;
        UBYTE active_before_exitcode = 0xFF;
        struct Task *owner_before_exitcode = reinterpret_cast<struct Task *>(1);
        WorkerThread t_child([&] {
            tls_task = &child;
            m68k_gil_obtain(ctx);
            m68k_write32(ctx, exit_on_aud0, 1);
            m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_AUD0 | INTF_VERTB);
            ULONG regs[15] = {};
            regs[14] = ctx->m68k_sysbase;
            child_rc = M68KEmu_RunTask(ctx, child_loop_pc, ctx->stack_top - 0x400, regs);
            active_before_exitcode = ctx->chipset.irq_active;
            owner_before_exitcode = ctx->chipset.irq[4].owner;
            /* Simulated ch->exitcode runs after M68KEmu_RunTask() and before m68k_ts_drop(). */
            exit_rc = M68KEmu_RunTask(ctx, exitcode_pc, ctx->stack_top - 0x400, regs);
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
        });
        g_irq_handler_gate.wait_entered();

        WorkerThread t_peer([&] {
            tls_task = &peer;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu(ctx);
                setup_cpu_at(cpu, child_loop_pc, ctx->stack_top - 0x800);
                cpu.ts->cur_cpu = &cpu;
                peer_got = m68k_wait_sigs(ctx, app_sig);
                cpu.ts->cur_cpu = nullptr;
            }
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(peer_done);
        });
        wait_blocked_or_done(peer, peer_done, 1, app_sig);
        check(is_task_waiting(peer, app_sig) && m68k_read32(ctx, vbl_count) == 0,
              "9a: peer parked in chipset Wait with L3 VBL masked by child L4");
        unsigned waits_before = task_wait_count(peer);

        g_irq_handler_gate.release();
        t_child.join();

        check(child_rc == 77 && exit_rc == 99 && m68k_read32(ctx, aud0_count) == 1,
              "9a: child exited from L4 AUD0 handler and ran exitcode");
        check(active_before_exitcode == 0 && owner_before_exitcode == nullptr,
              "9a: L4 dispatch and owner cleared when CPU left, before exitcode");

        /* Peer must wake from Wait() and service the already-pending lower-level L3 VERTB. */
        wait_blocked_or_done(peer, peer_done, waits_before + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(m68k_read32(ctx, vbl_count) == 1 && !(ctx->chipset.intreq & INTF_VERTB) &&
              ctx->chipset.irq_active == 0 && !ctx->chipset.irq[3].owner,
              "9a: peer woke and serviced lower-level L3 VBL after L4 abandon");
        unsigned waits_after_l3 = task_wait_count(peer);
        /* Now raise the same level (L4 AUD0) with exit_on_aud0 == 0: peer must take it too. */
        m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_AUD0);
        m68k_gil_release(ctx);

        wait_blocked_or_done(peer, peer_done, waits_after_l3 + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(m68k_read32(ctx, aud0_count) == 2 && !(ctx->chipset.intreq & INTF_AUD0) &&
              ctx->chipset.irq_active == 0 && !ctx->chipset.irq[4].owner,
              "9a: peer serviced same-level L4 AUD0 after L4 abandon");
        m68k_gil_release(ctx);

        engine_busy_signal(&peer.task, app_sig);
        t_peer.join();
        check(peer_got == app_sig, "9a: peer Wait returned app_sig cleanly");
        reset_leftover_irq();
    }

    /* Case 9b: Child calls Exit() inside a CIA-A Timer A (level 2) handler while
       CIA-A Timer B is also pending and a peer sleeps in Wait(). Clearing icr_running
       and level 2 lets the peer wake and service Timer B immediately. */
    {
        HostTask peer, child;
        reset_host_task(peer);
        reset_host_task(child);
        const ULONG app_sig = 1u << 17;
        std::atomic<bool> peer_done{false};
        ULONG peer_got = 0;

        m68k_gil_obtain(ctx);
        m68k_chipset_write16(ctx, 0x09C, 0x7FFF);
        m68k_chipset_write16(ctx, 0x09A, INTF_AUD0 | INTF_VERTB);
        m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_PORTS);
        m68k_cia_vector(ctx, 0, 0, cia_a_is, TRUE);
        m68k_cia_vector(ctx, 0, 1, cia_b_is, TRUE);
        m68k_cia_able(ctx, 0, 0x80u | 0x03u);
        m68k_gil_release(ctx);

        g_irq_handler_gate.arm();
        ULONG child_rc = 0;
        UBYTE active_after = 0xFF, icr_running_after = 0xFF, icr_seen = 0xFF;
        struct Task *owner_after = reinterpret_cast<struct Task *>(1);
        WorkerThread t_child([&] {
            tls_task = &child;
            m68k_gil_obtain(ctx);
            m68k_cia_set(ctx, 0, 0x80u | 0x03u);
            ULONG regs[15] = {};
            regs[14] = ctx->m68k_sysbase;
            child_rc = M68KEmu_RunTask(ctx, child_loop_pc, ctx->stack_top - 0x400, regs);
            active_after = ctx->chipset.irq_active;
            owner_after = ctx->chipset.irq[2].owner;
            icr_running_after = ctx->chipset.cia[0].icr_running;
            icr_seen = m68k_cia_set(ctx, 0, 0);
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
        });
        g_irq_handler_gate.wait_entered();

        WorkerThread t_peer([&] {
            tls_task = &peer;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu(ctx);
                setup_cpu_at(cpu, child_loop_pc, ctx->stack_top - 0x800);
                cpu.ts->cur_cpu = &cpu;
                peer_got = m68k_wait_sigs(ctx, app_sig);
                cpu.ts->cur_cpu = nullptr;
            }
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(peer_done);
        });
        wait_blocked_or_done(peer, peer_done, 1, app_sig);
        check(is_task_waiting(peer, app_sig) && m68k_read32(ctx, cia_b_count) == 0,
              "9b: peer parked in Wait with CIA-A Timer B masked by child L2");
        unsigned waits_before = task_wait_count(peer);

        g_irq_handler_gate.release();
        t_child.join();

        check(child_rc == 55 && m68k_read32(ctx, cia_a_count) == 1,
              "9b: child exited from CIA-A Timer A handler");
        check(active_after == 0 && owner_after == nullptr && icr_running_after == 0 &&
              !(icr_seen & 0x01u) && (icr_seen & 0x02u),
              "9b: L2 dispatch, owner and CIA icr_running cleared with Timer B still pending");

        wait_blocked_or_done(peer, peer_done, waits_before + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(m68k_read32(ctx, cia_b_count) == 1 && ctx->chipset.irq_active == 0 &&
              ctx->chipset.cia[0].icr_running == 0,
              "9b: peer woke and serviced remaining CIA-A Timer B after abandon");
        m68k_cia_vector(ctx, 0, 0, cia_a_is, FALSE);
        m68k_cia_vector(ctx, 0, 1, cia_b_is, FALSE);
        m68k_gil_release(ctx);

        engine_busy_signal(&peer.task, app_sig);
        t_peer.join();
        check(peer_got == app_sig, "9b: peer Wait returned app_sig cleanly");
        reset_leftover_irq();
    }

    /* Case 9c: Second line of defense -- m68k_ts_drop() abandons a dispatch even
       when a task drops without going through M68KEmu_RunTask(), waking a peer. */
    {
        HostTask peer, child;
        reset_host_task(peer);
        reset_host_task(child);
        const ULONG app_sig = 1u << 18;
        std::atomic<bool> peer_done{false};
        ULONG peer_got = 0;

        m68k_gil_obtain(ctx);
        m68k_write32(ctx, vbl_count, 0);
        m68k_chipset_write16(ctx, 0x09C, 0x7FFF);
        m68k_chipset_write16(ctx, 0x09A, INTF_PORTS);
        m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_VERTB);
        m68k_gil_release(ctx);

        WorkerThread t_child_start([&] {
            tls_task = &child;
            m68k_gil_obtain(ctx);
            m68k_ts(ctx);
            m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_VERTB);
            m68k_chipset_irq_start(ctx, 3);
            check((ctx->chipset.irq_active & (1U << 3)) && ctx->chipset.irq[3].owner == &child.task,
                  "9c: child owns L3 before m68k_ts_drop");
            m68k_gil_release(ctx);
        });
        t_child_start.join();

        WorkerThread t_peer([&] {
            tls_task = &peer;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu(ctx);
                setup_cpu_at(cpu, child_loop_pc, ctx->stack_top - 0x800);
                cpu.ts->cur_cpu = &cpu;
                peer_got = m68k_wait_sigs(ctx, app_sig);
                cpu.ts->cur_cpu = nullptr;
            }
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(peer_done);
        });
        wait_blocked_or_done(peer, peer_done, 1, app_sig);
        check(is_task_waiting(peer, app_sig) && m68k_read32(ctx, vbl_count) == 0,
              "9c: peer parked in Wait with L3 VBL masked by child");
        unsigned waits_before = task_wait_count(peer);

        WorkerThread t_child_drop([&] {
            tls_task = &child;
            m68k_gil_obtain(ctx);
            m68k_ts_drop(ctx);
            check(ctx->chipset.irq_active == 0 && ctx->chipset.irq[3].owner == nullptr,
                  "9c: m68k_ts_drop cleared L3 dispatch and owner");
            m68k_gil_release(ctx);
        });
        t_child_drop.join();

        wait_blocked_or_done(peer, peer_done, waits_before + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(m68k_read32(ctx, vbl_count) == 1 && !(ctx->chipset.intreq & INTF_VERTB) &&
              ctx->chipset.irq_active == 0,
              "9c: m68k_ts_drop woke sleeping peer to service pending L3 VBL");
        m68k_gil_release(ctx);

        engine_busy_signal(&peer.task, app_sig);
        t_peer.join();
        check(peer_got == app_sig, "9c: peer Wait returned app_sig cleanly");
        reset_leftover_irq();
    }

    /* Case 9d: Abandoning child B's level 4 leaves task A's level 3 untouched. */
    {
        HostTask task_a, task_b;
        reset_host_task(task_a);
        reset_host_task(task_b);

        m68k_gil_obtain(ctx);
        m68k_chipset_write16(ctx, 0x09C, 0x7FFF);
        m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_AUD0 | INTF_VERTB);
        m68k_gil_release(ctx);

        WorkerThread ta_enter([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            m68k_ts(ctx);
            m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_VERTB);
            m68k_chipset_irq_start(ctx, 3);
            m68k_gil_release(ctx);
        });
        ta_enter.join();

        WorkerThread tb_exit([&] {
            tls_task = &task_b;
            m68k_gil_obtain(ctx);
            m68k_write32(ctx, exit_on_aud0, 1);
            m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_AUD0);
            ULONG regs[15] = {};
            regs[14] = ctx->m68k_sysbase;
            ULONG rc = M68KEmu_RunTask(ctx, child_loop_pc, ctx->stack_top - 0x400, regs);
            check(rc == 77 && ctx->chipset.irq_active == (1U << 3) &&
                  ctx->chipset.irq[3].owner == &task_a.task && ctx->chipset.irq[4].owner == nullptr,
                  "9d: abandoning task B L4 kept task A L3 intact");
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
        });
        tb_exit.join();

        WorkerThread ta_drop([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            m68k_ts_drop(ctx);
            check(ctx->chipset.irq_active == 0 && ctx->chipset.irq[3].owner == nullptr,
                  "9d: task A drop cleared remaining L3 dispatch");
            m68k_gil_release(ctx);
        });
        ta_drop.join();
    }

    /* Case 9e: A nested callback takes AUD0 and stops in Exit() while the
       same task still owns a lower dispatch started before the callback. */
    {
        HostTask peer, caller;
        const ULONG app_sig = 1u << 19;
        const unsigned enclosing_level = 2;
        const unsigned enclosing_bit = 1U << enclosing_level;
        std::atomic<bool> peer_done{false};
        ULONG peer_got = 0;

        m68k_gil_obtain(ctx);
        m68k_write32(ctx, aud0_count, 0);
        m68k_write32(ctx, vbl_count, 0);
        m68k_chipset_write16(ctx, 0x09C, 0x7FFF);
        m68k_chipset_add_int_server(ctx, INTB_PORTS, cia_b_is);
        m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_PORTS | INTF_VERTB | INTF_AUD0);
        m68k_gil_release(ctx);

        g_irq_handler_gate.arm();
        WorkerThread t_caller([&] {
            tls_task = &caller;
            m68k_gil_obtain(ctx);
            {
                AROSMoira outer(ctx);
                setup_cpu_at(outer, child_loop_pc, ctx->stack_top - 0x400);
                m68k_write32(ctx, exit_on_aud0, 1);
                m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_PORTS | INTF_AUD0 | INTF_VERTB);
                m68k_chipset_irq_start(ctx, enclosing_level);
                struct M68KIrqCall enclosing_call = {};
                check(m68k_chipset_irq_next(ctx, enclosing_level, 0, &enclosing_call) &&
                      enclosing_call.code == cia_b_code,
                      "9e: caller has an enclosing level 2 server dispatch");
                ULONG regs[15] = {};
                ULONG rc = M68KEmu_Call68k(ctx, &outer, child_loop_pc, regs);
                check(rc == 77 && ctx->running && outer.ts->running && m68k_read32(ctx, aud0_count) == 1,
                      "9e: nested AUD0 handler called Exit and the caller is still running");
            }
            check(!(ctx->chipset.irq_active & (1U << 4)) && ctx->chipset.irq[4].owner == nullptr,
                  "9e: returning from the nested call cleared level 4 and its owner");
            check((ctx->chipset.irq_active & enclosing_bit) &&
                  ctx->chipset.irq[enclosing_level].owner == &caller.task &&
                  ctx->chipset.irq[enclosing_level].shared == INTF_PORTS,
                  "9e: returning from the nested call kept the caller's enclosing dispatch");
            m68k_gil_release(ctx);
        });
        const bool reached_handler = g_irq_handler_gate.wait_entered();

        WorkerThread t_peer([&] {
            tls_task = &peer;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu(ctx);
                setup_cpu_at(cpu, child_loop_pc, ctx->stack_top - 0x800);
                cpu.ts->cur_cpu = &cpu;
                peer_got = m68k_wait_sigs(ctx, app_sig);
                cpu.ts->cur_cpu = nullptr;
            }
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(peer_done);
        });
        wait_blocked_or_done(peer, peer_done, 1, app_sig);
        m68k_gil_obtain(ctx);
        check(reached_handler, "9e: the nested call reached its AUD0 handler");
        check(is_task_waiting(peer, app_sig) && ctx->chipset.irq[4].owner == &caller.task &&
              (ctx->chipset.intreq & INTF_VERTB) && !m68k_read32(ctx, vbl_count),
              "9e: peer parked with level 3 VBL masked by the nested level 4");
        const unsigned waits_before = task_wait_count(peer);
        m68k_gil_release(ctx);

        g_irq_handler_gate.release();
        t_caller.join();

        wait_blocked_or_done(peer, peer_done, waits_before + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(is_task_waiting(peer, app_sig, waits_before + 1) &&
              m68k_read32(ctx, vbl_count) == 1 && !(ctx->chipset.intreq & INTF_VERTB),
              "9e: nested callback cleanup woke the peer to service level 3 VBL");
        m68k_gil_release(ctx);

        engine_busy_signal(&peer.task, app_sig);
        t_peer.join();
        check(peer_got == app_sig, "9e: peer Wait returned app_sig cleanly");

        WorkerThread t_caller_drop([&] {
            tls_task = &caller;
            m68k_gil_obtain(ctx);
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
        });
        t_caller_drop.join();
    }

    m68k_gil_obtain(ctx);
    check(!ctx->faulted && d.err_state_count == 0, "9: no fault or busy-engine calls");
    m68k_gil_release(ctx);
    destroy_ctx_clean(ctx);
    finish_group("group9 abandoned IRQ in service");
}

/* ---- Group 10: AddTask runner with active engine and abandoned IRQ ------- */

static void fault_wakes_quiet_wait()
{
    M68KEmuLibBase base = {};
    TestDomain domain;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &domain);
    HostTask sleeper;
    reset_host_task(sleeper);
    sleeper.hold_wait_return = true;
    const ULONG app_signal = 1u << 16;
    std::atomic<bool> done{false};
    ULONG received = app_signal;

    m68k_gil_obtain(ctx);
    m68k_chipset_write16(ctx, 0x09A, 0x7FFF);  /* No chipset wake source. */
    m68k_gil_release(ctx);
    WorkerThread thread([&] {
        tls_task = &sleeper;
        m68k_gil_obtain(ctx);
        received = m68k_wait_sigs(ctx, app_signal);
        m68k_ts_drop(ctx);
        m68k_gil_release(ctx);
        publish_checkpoint(done);
    });
    wait_for_checkpoint([&] {
        return done.load() || is_task_waiting(sleeper, app_signal);
    });

    m68k_gil_obtain(ctx);
    check(is_task_waiting(sleeper, app_signal) && ctx->chipset_waiters,
          "quiet bridge Wait registers before parking");
    m68k_program_stop(ctx, FALSE);
    check(ctx->chipset_waiters != nullptr, "normal stop leaves the runner's wait registered");
    m68k_program_stop(ctx, TRUE);
    const bool detached = !ctx->chipset_waiters;
    m68k_gil_release(ctx);

    if (!detached)
        engine_busy_signal(&sleeper.task, app_signal);  /* Let the older path finish. */
    /* A lock wait after the fault would also increment wait_count. */
    {
        std::lock_guard<std::mutex> lk(sleeper.mu);
        sleeper.hold_wait_return = false;
    }
    sleeper.cv.notify_one();
    thread.join();
    check(detached && received == 0 && ctx->faulted && task_wait_count(sleeper) == 1,
          "fault wakes a quiet Wait without an application signal or a second wait");
    destroy_ctx_clean(ctx);
}

static void group10_addtask_engine_and_irq()
{
    /* Case 10a: AddTask worker starts while peer's engine run() is parked in Paula
       MMIO wait. Must run integer code immediately without eager FPU attach
       (no ERR_STATE), wait for engine idle at its first FPU instruction, attach
       with reset FPU state, complete FPU work, and execute finalPC on normal RTS. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        g_child_ran_int.store(false);
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        ULONG final_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
        ULONG final_code = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
        assert(final_count && final_code);
        /* finalPC: ADDQ.L #1,(final_count).L; RTS */
        m68k_write16(ctx, final_code + 0, 0x52B9);
        m68k_write32(ctx, final_code + 2, final_count);
        m68k_write16(ctx, final_code + 6, 0x4E75);

        const UWORD nop_prog[] = {0x4E71, 0x4E71, 0x4E71};
        /* JSR (A0) [marker]; FPU; MOVEQ #42,D0; RTS */
        const UWORD worker_prog[] = {0x4E90, 0xF200, 0x0000, 0x702A, 0x4E75};
        const UWORD thunk_code[] = {0xA000, 0x0000, 0x0000, 0x0000};
        const M68KThunkEntry thunks[] = {{6, child_marker_thunk}};

        ULONG run_pc = write_words(ctx, nop_prog, 3);
        ULONG thunk_pc = write_words(ctx, thunk_code, 4);

        ctx->num_libs = 1;
        ctx->libs[0].jt_start = thunk_pc;
        ctx->libs[0].m68k_addr = thunk_pc + 6;
        ctx->libs[0].thunks = thunks;
        ctx->libs[0].num_thunks = 1;

        HostTask task_a, task_worker;
        reset_host_task(task_a);
        reset_host_task(task_worker);

        d.mmio_run_pc = run_pc + 2;
        d.mmio_run_addr = 0xDFF0A8;
        d.mmio_run_val = 28;
        g_audio_gate.arm();

        WorkerThread ta([&] {
            tls_task = &task_a;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu_a(ctx);
                setup_cpu_at(cpu_a, run_pc, ctx->stack_top - 0x200);
                run_mmio_slice(cpu_a, run_pc);
                cpu_a.engDrop();
            }
            m68k_gil_release(ctx);
        });
        check(g_audio_gate.wait_for_entry(), "10a: Task A in Paula WaitIO");

        std::atomic<bool> worker_done{false};
        WorkerThread tw([&] {
            tls_task = &task_worker;
            m68k_gil_obtain(ctx);
            ULONG regs[15] = {};
            regs[8] = thunk_pc;
            const ULONG worker_pc = write_words(ctx, worker_prog, 5);
            const ULONG worker_sp = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096;
            M68KEmu_RunExecTask(ctx, worker_pc, final_code, worker_sp, regs);
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(worker_done);
        });

        wait_blocked_or_done(task_worker, worker_done);
        check(g_child_ran_int.load(),
              "10a: AddTask worker started and ran integer code while engine active");
        check(is_task_waiting(task_worker, SIGF_M68KEMU) && !worker_done.load(),
              "10a: AddTask worker waited cleanly for engine idle at its first FPU op");

        g_audio_gate.release_io();
        ta.join();
        tw.join();

        check(!ctx->faulted && d.err_state_count == 0 && m68k_read32(ctx, final_count) == 1,
              "10a: AddTask worker completed FPU and finalPC with zero ERR_STATE");
        check(d.fp_log.size() == 1 && d.fp_log[0].reset_bank && d.fp_log[0].null_frame,
              "10a: AddTask worker attached with fresh reset FPU state");
        destroy_ctx_clean(ctx);
    }

    /* Case 10b: AddTask worker leaves from inside a level-4 AUD0 handler via
       M68KEmu_StopCpu (self-removal/Exit). M68KEmu_RunExecTask() must drop the
       owned IRQ level through m68k_chipset_irq_task_drop() before returning
       (and before m68k_ts_drop()), skipping finalPC and waking a sleeping peer. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);
        ctx->low_guard = FALSE;
        install_chipset_irq(ctx);
        ctx->low_guard = TRUE;

        static const M68KThunkEntry dos_thunks[] = {
            {144, thunk_dos_Exit_m},
            {150, engine_busy_irq_gate_thunk}
        };
        ULONG dosbase = M68KEmu_SetupLibBase(ctx, 0, "dos.library", 160, dos_thunks, 2, nullptr, 0);
        assert(dosbase != 0);

        ULONG aud0_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
        ULONG exit_on_aud0 = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
        ULONG vbl_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
        ULONG final_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
        ULONG code = M68KEmu_HeapAlloc(ctx, 0x100, MEMF_CLEAR);
        assert(aud0_count && exit_on_aud0 && vbl_count && final_count && code);

        auto emit16 = [&](ULONG &p, UWORD w) { m68k_write16(ctx, p, w); p += 2; };
        auto emit32 = [&](ULONG &p, ULONG v) { emit16(p, UWORD(v >> 16)); emit16(p, UWORD(v)); };

        ULONG worker_loop_pc = code;
        {
            ULONG p = worker_loop_pc;
            emit16(p, 0x7E20);
            emit16(p, 0x4E71);
            emit16(p, 0x51CF); emit16(p, 0xFFFC);
            emit16(p, 0x4E75);
        }
        ULONG final_pc = code + 0x10;
        {
            ULONG p = final_pc;
            emit16(p, 0x52B9); emit32(p, final_count);
            emit16(p, 0x4E75);
        }
        ULONG aud0_code = code + 0x20;
        {
            ULONG p = aud0_code;
            emit16(p, 0x52B9); emit32(p, aud0_count);
            emit16(p, 0x4AB9); emit32(p, exit_on_aud0);
            ULONG beq_at = p;
            emit16(p, 0x6700);
            emit16(p, 0x42B9); emit32(p, exit_on_aud0);
            emit16(p, 0x2C7C); emit32(p, dosbase);
            emit16(p, 0x4EAE); emit16(p, 0xFF6A);
            emit16(p, 0x724D);
            emit16(p, 0x4EAE); emit16(p, 0xFF70);
            ULONG done_at = p;
            emit16(p, 0x4E75);
            m68k_write16(ctx, beq_at, UWORD(0x6700u | ((done_at - (beq_at + 2)) & 0xFFu)));
        }
        ULONG vbl_code = code + 0x60;
        {
            ULONG p = vbl_code;
            emit16(p, 0x52B9); emit32(p, vbl_count);
            emit16(p, 0x7000);
            emit16(p, 0x4E75);
        }

        ULONG aud0_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
        ULONG vbl_is = M68KEmu_HeapAlloc(ctx, IRQ_IS_SIZE, MEMF_CLEAR);
        m68k_write32(ctx, aud0_is + IRQ_IS_CODE, aud0_code);
        m68k_write32(ctx, vbl_is + IRQ_IS_CODE, vbl_code);

        m68k_gil_obtain(ctx);
        m68k_chipset_set_int_vector(ctx, INTB_AUD0, aud0_is);
        m68k_chipset_add_int_server(ctx, INTB_VERTB, vbl_is);
        m68k_chipset_write16(ctx, 0x09C, 0x7FFF);
        m68k_chipset_write16(ctx, 0x09A, INTF_SETCLR | INTF_INTEN | INTF_AUD0 | INTF_VERTB);
        m68k_gil_release(ctx);

        HostTask peer, worker_task;
        reset_host_task(peer);
        reset_host_task(worker_task);
        const ULONG app_sig = 1u << 19;
        std::atomic<bool> peer_done{false};
        ULONG peer_got = 0;

        g_irq_handler_gate.arm();
        UBYTE active_before_drop = 0xFF;
        struct Task *owner_before_drop = reinterpret_cast<struct Task *>(1);
        WorkerThread t_worker([&] {
            tls_task = &worker_task;
            m68k_gil_obtain(ctx);
            m68k_write32(ctx, exit_on_aud0, 1);
            m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_AUD0 | INTF_VERTB);
            ULONG regs[15] = {};
            regs[14] = ctx->m68k_sysbase;
            const ULONG worker_sp = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096;
            M68KEmu_RunExecTask(ctx, worker_loop_pc, final_pc, worker_sp, regs);
            active_before_drop = ctx->chipset.irq_active;
            owner_before_drop = ctx->chipset.irq[4].owner;
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
        });
        g_irq_handler_gate.wait_entered();

        WorkerThread t_peer([&] {
            tls_task = &peer;
            m68k_gil_obtain(ctx);
            {
                AROSMoira cpu(ctx);
                setup_cpu_at(cpu, worker_loop_pc, ctx->stack_top - 0x800);
                cpu.ts->cur_cpu = &cpu;
                peer_got = m68k_wait_sigs(ctx, app_sig);
                cpu.ts->cur_cpu = nullptr;
            }
            m68k_ts_drop(ctx);
            m68k_gil_release(ctx);
            publish_checkpoint(peer_done);
        });
        wait_blocked_or_done(peer, peer_done, 1, app_sig);
        unsigned waits_before = task_wait_count(peer);

        g_irq_handler_gate.release();
        t_worker.join();

        check(active_before_drop == 0 && owner_before_drop == nullptr &&
              m68k_read32(ctx, final_count) == 0 && m68k_read32(ctx, aud0_count) == 1,
              "10b: M68KEmu_RunExecTask dropped L4 IRQ before m68k_ts_drop and skipped finalPC");

        wait_blocked_or_done(peer, peer_done, waits_before + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(m68k_read32(ctx, vbl_count) == 1 && !(ctx->chipset.intreq & INTF_VERTB) &&
              ctx->chipset.irq_active == 0,
              "10b: peer woke and serviced lower-level L3 VBL after AddTask worker exited IRQ");
        unsigned waits_after_l3 = task_wait_count(peer);
        m68k_chipset_write16(ctx, 0x09C, INTF_SETCLR | INTF_AUD0);
        m68k_gil_release(ctx);

        wait_blocked_or_done(peer, peer_done, waits_after_l3 + 1, app_sig);
        m68k_gil_obtain(ctx);
        check(m68k_read32(ctx, aud0_count) == 2 && ctx->chipset.irq_active == 0,
              "10b: peer serviced same-level L4 AUD0 after AddTask worker exited IRQ");
        m68k_gil_release(ctx);

        engine_busy_signal(&peer.task, app_sig);
        t_peer.join();
        check(peer_got == app_sig && !ctx->faulted && d.err_state_count == 0,
              "10b: peer Wait returned app_sig with zero faults");
        destroy_ctx_clean(ctx);
    }

    finish_group("group10 AddTask engine and IRQ");
}

static IPTR engine_busy_thunk_Wait(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_wait_sigs(ctx, M68KEmu_GetD(cpu, 0));
}

struct ExecWorkerHarness
{
    HostTask host_task;

    void bind(M68KEmuContext *ctx, ULONG guest_task, ULONG entry, ULONG final_pc, ULONG sp)
    {
        reset_host_task(host_task);
        auto *run = static_cast<M68KExecTask *>(AllocVec(sizeof(M68KExecTask), MEMF_ANY | MEMF_CLEAR));
        assert(run != nullptr);
        run->ctx = ctx;
        run->task = guest_task;
        run->entry = entry;
        run->final = final_pc;
        run->sp = sp;
        host_task.task.tc_UserData = run;

        UWORD idx = ctx->num_shadows++;
        std::memset(&ctx->shadow_map[idx], 0, sizeof(ctx->shadow_map[idx]));
        ctx->shadow_map[idx].m68k_addr = guest_task;
        ctx->shadow_map[idx].native_ptr = &host_task.task;
        ctx->shadow_map[idx].exec_task = TRUE;

        HostTask *prev = tls_task;
        tls_task = &host_task;
        assert(m68k_ts(ctx) != nullptr);
        tls_task = prev;

        ctx->num_children++;
        ctx->alive++;

    }

    void execute()
    {
        tls_task = &host_task;
        exec_task_entry();
    }
};

enum class RemovalWait
{
    signal, timer, fallback, callback, orphan_callback, native_io, native_timeout,
    orphan_timeout, second_native
};

struct RemovalEntries { ULONG worker, caller, final; };

static RemovalEntries removal_entries(M68KEmuContext *ctx, RemovalWait wait,
                                      ULONG task, ULONG markers, ULONG sig)
{
    auto high = [](ULONG v) { return static_cast<UWORD>(v >> 16); };
    auto low = [](ULONG v) { return static_cast<UWORD>(v); };
    const UWORD signal_worker[] = {0x203C, high(sig), low(sig), 0x4EAE, 0xFEC2,
                                   0x52B9, high(markers), low(markers), 0x4E75};
    const UWORD engine_worker[] = {0x4E71, 0x4E71, 0x4E71,
                                   0x52B9, high(markers), low(markers), 0x4E75};
    const UWORD caller[] = {0x227C, high(task), low(task), 0x4EAE, 0xFEE0,
                            0x52B9, high(markers + 4), low(markers + 4), 0x704D, 0x4E75};
    const UWORD final_code[] = {0x52B9, high(markers + 8), low(markers + 8), 0x4E75};
    const ULONG signal_pc = write_words(ctx, signal_worker, std::size(signal_worker));
    const UWORD timer_worker[] = {0x720A, 0x4EAE, 0xFF3A,
                                  0x52B9, high(markers), low(markers), 0x4E75};
    const UWORD callback_worker[] = {0x207C, high(signal_pc), low(signal_pc), 0x4EAE, 0xFEE6,
                                     0x52B9, high(markers + 12), low(markers + 12), 0x4E75};
    ULONG worker_pc = signal_pc;
    if (wait == RemovalWait::native_io || wait == RemovalWait::native_timeout ||
        wait == RemovalWait::orphan_timeout || wait == RemovalWait::second_native)
        worker_pc = write_words(ctx, engine_worker, std::size(engine_worker));
    if (wait == RemovalWait::timer || wait == RemovalWait::fallback)
        worker_pc = write_words(ctx, timer_worker, std::size(timer_worker));
    if (wait == RemovalWait::callback || wait == RemovalWait::orphan_callback)
        worker_pc = write_words(ctx, callback_worker, std::size(callback_worker));
    return {worker_pc, write_words(ctx, caller, std::size(caller)),
            write_words(ctx, final_code, std::size(final_code))};
}

static void setup_removal_exec(M68KEmuContext *ctx)
{
    static const M68KThunkEntry thunks[] = {
        {198, [](M68KEmuContext *c, void *cpu) -> IPTR {
            m68k_delay_ticks(c, M68KEmu_GetD(cpu, 1));
            return 0;
        }},
        {282, [](M68KEmuContext *c, void *cpu) -> IPTR {
            ULONG regs[15] = {};
            regs[14] = c->m68k_sysbase;
            return M68KEmu_Call68k(c, cpu, M68KEmu_GetA(cpu, 0), regs);
        }},
        {288, engine_busy_thunk_RemTask},
        {318, engine_busy_thunk_Wait},
    };
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 330,
                                           thunks, std::size(thunks), nullptr, 0);
    assert(ctx->m68k_sysbase);
}

static void setup_delay_timer(DelayTimer mode)
{
    delay_timer = mode;
    delay_aborts = delay_closes = delay_deletes = unlinked_removals = 0;
    watched_delay = nullptr;
}

static bool delay_timer_clean()
{
    return unlinked_removals == 0 && delay_closes == 1 && delay_deletes == 2;
}

static void addtask_delay_returns()
{
    M68KEmuLibBase base = {};
    TestDomain domain;
    setup_delay_timer(DelayTimer::complete);
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &domain);
    setup_removal_exec(ctx);
    const ULONG task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    const ULONG markers = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
    const auto entries = removal_entries(ctx, RemovalWait::timer, task, markers, 0);

    ExecWorkerHarness target;
    m68k_gil_obtain(ctx);
    m68k_chipset_write16(ctx, CUSTOM_INTENA, INTF_INTEN);
    const ULONG stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR);
    target.bind(ctx, task, entries.worker, entries.final, stack + 4096);
    m68k_gil_release(ctx);

    WorkerThread thread([&] { target.execute(); });
    thread.join();
    check(m68k_read32(ctx, markers) == 1 && m68k_read32(ctx, markers + 8) == 1 &&
          !ctx->faulted && delay_timer_clean(),
          "normal Delay return closes and frees its timers without collecting an unsent request");
    setup_delay_timer(DelayTimer::disabled);
    destroy_ctx_clean(ctx);
}

struct RemovalResult
{
    bool parked, finished, survived, detached;
    ULONG caller_return;
};

static void check_removal_result(M68KEmuContext *ctx, RemovalWait wait, ULONG markers,
                                 const RemovalResult &result)
{
    const bool stopped = result.parked && !m68k_read32(ctx, markers) &&
                         !m68k_read32(ctx, markers + 8);
    if (wait == RemovalWait::native_timeout || wait == RemovalWait::orphan_timeout ||
        wait == RemovalWait::second_native)
    {
        check(stopped && main_delay_ticks == EXEC_REMOVE_WAIT_TICKS &&
              result.survived && native_timeout_logged && result.detached &&
              result.caller_return == 77 && m68k_read32(ctx, markers + 4) == 1,
              "only the caller continues while the stopped runner is still in native I/O");
        return;
    }
    check(stopped && result.survived && result.finished && result.caller_return == 77 &&
          m68k_read32(ctx, markers + 4) == 1,
          "RemTask waits for the runner to unwind and its caller finishes normally");
    if (wait == RemovalWait::callback || wait == RemovalWait::orphan_callback)
        check(!m68k_read32(ctx, markers + 12), "the outer callback frame stops too");
    if (wait == RemovalWait::timer)
    {
        check(delay_aborts == 1, "RemTask cancels the outstanding Delay timer");
        check(delay_timer_clean(),
              "RemTask closes and frees Delay timers without collecting an unsent request");
    }
}

static void remote_remtask_wait(RemovalWait wait)
{
    M68KEmuLibBase base = {};
    TestDomain domain;
    const bool second_native = wait == RemovalWait::second_native;
    const bool orphan = wait == RemovalWait::orphan_callback || wait == RemovalWait::orphan_timeout;
    const bool timeout = second_native || wait == RemovalWait::native_timeout ||
                         wait == RemovalWait::orphan_timeout;
    const bool engine_wait = timeout || wait == RemovalWait::native_io;
    const bool fallback = wait == RemovalWait::fallback;
    g_audio_gate.reset();
    setup_delay_timer((wait == RemovalWait::timer) ? DelayTimer::pending : DelayTimer::disabled);
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &domain);
    const ULONG holds = ctx->alive;

    setup_removal_exec(ctx);
    const ULONG task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    const ULONG markers = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
    const ULONG sig = 1u << 20;
    const auto entries = removal_entries(ctx, wait, task, markers, sig);

    AudioGate abort_gate;
    if (second_native)
    {
        abort_gate.arm(true);
        audio_abort_gate = &abort_gate;
    }
    if (engine_wait)
    {
        domain.mmio_run_pc = entries.worker + 2;
        domain.mmio_run_addr = 0xDFF0A8;
        domain.mmio_run_val = 28;
        if (second_native)
        {
            domain.mmio_run_addr = 0xDFF096;
            domain.mmio_run_val = 1;      /* stop AUD0 DMA: reclaim, then CMD_FLUSH */
        }
        g_audio_gate.arm(true);
    }

    ExecWorkerHarness target;
    m68k_gil_obtain(ctx);
    m68k_chipset_write16(ctx, 0x09A, 0x7FFF);
    const ULONG stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR);
    if (orphan)
        fail_task_state_for = &target.host_task.task;
    target.bind(ctx, task, entries.worker, entries.final, stack + 4096);
    target.host_task.hold_delay_return = fallback;
    m68k_gil_release(ctx);

    std::atomic<bool> worker_done{false};
    WorkerThread thread([&] {
        target.execute();
        publish_checkpoint(worker_done);
    });
    const bool engine_parked = engine_wait &&
        ((second_native) ? abort_gate.wait_for_entry() : g_audio_gate.wait_for_entry());
    const ULONG mask = (wait == RemovalWait::timer) ? SIGF_M68KEMU : sig;
    const bool delay_parked = fallback && wait_for_delay(target.host_task);
    if (!engine_wait && !fallback)
        wait_blocked_or_done(target.host_task, worker_done, 1, mask);

    m68k_gil_obtain(ctx);
    bool parked = is_task_waiting(target.host_task, mask) && ctx->chipset_waiters;
    if (engine_wait)
        parked = engine_parked && ctx->eng_active;
    else if (fallback)
        parked = delay_parked;
    if (wait == RemovalWait::timer && parked)
    {
        auto *ts = m68k_ts_find(ctx, &target.host_task.task);
        if (ts && ts->delay_req)
            watched_delay = &ts->delay_req->tr_node;
        check(watched_delay && !CheckIO(watched_delay),
              "the parked runner has an outstanding Delay request");
    }
    if (wait == RemovalWait::orphan_callback)
        parked = parked && ctx->orphan.nest_depth == 1;
    if (orphan)
        parked = parked && !m68k_ts_find(ctx, &target.host_task.task);
    bool flush_parked = false;
    if (second_native)
        on_main_delay = [&] {
            if (main_delay_ticks == 1)
            {
                abort_gate.release_io();
                flush_parked = g_audio_gate.wait_for_entry();
            }
            if (main_delay_ticks == EXEC_REMOVE_WAIT_TICKS + 1)
                g_audio_gate.release_io();
        };
    else if (fallback)
        on_main_delay = [&] {
            if (main_delay_ticks == EXEC_REMOVE_WAIT_TICKS + 1)
                resume_delay(target.host_task);
        };
    else if (wait == RemovalWait::native_io)
        on_main_delay = [] { g_audio_gate.release_io(); };
    ULONG regs[15] = {};
    regs[14] = ctx->m68k_sysbase;
    main_delay_ticks = 0;
    native_timeout_logged = false;
    const ULONG result = M68KEmu_RunTask(ctx, entries.caller, ctx->stack_top - 0x200, regs);
    if (second_native)
        check(flush_parked && g_audio_gate.held() && !ctx->faulted && result == 77,
              "RemTask returns while CMD_FLUSH is still blocked after the first reclaim");
    on_main_delay = {};
    const RemovalResult removal = {
        parked,
        !ctx->num_children && !ctx->chipset_waiters &&
            !m68k_ts_find(ctx, &target.host_task.task) && !m68k_is_exec_task(ctx, task) &&
            (!orphan || !ctx->orphan.nest_depth),
        !ctx->faulted && ctx->running,
        timeout && g_audio_gate.held() && !worker_done.load() && ctx->num_children == 1 &&
            ctx->alive == holds + 1 && ctx->eng_active &&
            ctx->eng_caller == &target.host_task.task && !m68k_is_exec_task(ctx, task) &&
            (orphan || m68k_ts_find(ctx, &target.host_task.task)),
        result,
    };
    if (!timeout && !removal.finished)
        m68k_program_stop(ctx, TRUE);
    m68k_gil_release(ctx);

    if (engine_wait)
        g_audio_gate.release_io();
    if (second_native)
        abort_gate.release_io();
    if (fallback)
        resume_delay(target.host_task);
    thread.join();
    audio_abort_gate = nullptr;
    fail_task_state_for = nullptr;
    if (orphan)
    {
        m68k_gil_obtain(ctx);
        M68KEmu_FreeNestCpus(ctx, &ctx->orphan);
        m68k_gil_release(ctx);
    }
    check_removal_result(ctx, wait, markers, removal);
    if (fallback)
        check(main_delay_ticks > EXEC_REMOVE_WAIT_TICKS && target.host_task.delay_ticks == 1,
              "removal ends Delay after one fallback tick, even if the runner is scheduled late");
    if (engine_wait)
        check(domain.mmio_stops == 1 && !domain.err_state_count && removal.survived &&
              !ctx->faulted && !ctx->eng_active && !ctx->eng_caller && !ctx->detached &&
              !m68k_ts_find(ctx, &target.host_task.task),
              "engine MMIO reports the stop and releases the engine and task state on return");
    check(!m68k_is_exec_task(ctx, task) && ctx->num_children == 0 && ctx->alive == holds,
          "the stopped runner drops its task mapping and context hold");
    setup_delay_timer(DelayTimer::disabled);
    destroy_ctx_clean(ctx);
}

static void remote_remtask_waitport(bool native_port)
{
    M68KEmuLibBase base = {};
    TestDomain domain;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &domain);
    const ULONG holds = ctx->alive;

    static const M68KThunkEntry thunks[] = {
        {384, [](struct M68KEmuContext *c, void *cpu) -> IPTR {
            const IPTR result = engine_busy_thunk_WaitPort(c, cpu);
            check(result == 0, "WaitPort returns zero for an empty port after removal");
            return result;
        }},
    };
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 390, thunks, 1, nullptr, 0);
    assert(ctx->m68k_sysbase);
    const ULONG task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    const ULONG port_addr = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_MSGPORT, MEMF_CLEAR);
    const ULONG marker = M68KEmu_HeapAlloc(ctx, 8, MEMF_CLEAR);
    auto high = [](ULONG v) { return static_cast<UWORD>(v >> 16); };
    auto low = [](ULONG v) { return static_cast<UWORD>(v); };
    const UWORD worker[] = {0x207C, high(port_addr), low(port_addr), 0x4EAE, 0xFE80,
                            0x52B9, high(marker), low(marker), 0x4E75};
    const UWORD final_code[] = {0x52B9, high(marker + 4), low(marker + 4), 0x4E75};
    const ULONG entry = write_words(ctx, worker, std::size(worker));
    const ULONG final = write_words(ctx, final_code, std::size(final_code));
    constexpr UBYTE sigbit = 20;
    constexpr ULONG sig = 1UL << sigbit;
    ExecWorkerHarness target;
    struct MsgPort port = {};

    m68k_gil_obtain(ctx);
    m68k_chipset_write16(ctx, 0x09A, 0x7FFF);
    target.bind(ctx, task, entry, final, M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096);
    if (native_port)
    {
        port.mp_Flags = PA_SIGNAL;
        port.mp_SigTask = &target.host_task.task;
        port.mp_SigBit = sigbit;
        NEWLIST(&port.mp_MsgList);
        const UWORD slot = ctx->num_shadows++;
        ctx->shadow_map[slot].m68k_addr = port_addr;
        ctx->shadow_map[slot].native_ptr = &port;
    }
    else
    {
        ctx->mem[port_addr + 15] = sigbit;
        const ULONG list = port_addr + 20;
        m68k_write32(ctx, list, list + 4);
        m68k_write32(ctx, list + 8, list);
    }
    m68k_gil_release(ctx);

    std::atomic<bool> done{false};
    WorkerThread thread([&] {
        target.execute();
        publish_checkpoint(done);
    });
    wait_blocked_or_done(target.host_task, done, 1, sig);

    m68k_gil_obtain(ctx);
    const bool parked = is_task_waiting(target.host_task, sig) && ctx->chipset_waiters;
    {
        AROSMoira remover(ctx);
        remover.setA(1, task);
        engine_busy_thunk_RemTask(ctx, &remover);
    }
    const bool stopped = !ctx->faulted && ctx->running && !ctx->chipset_waiters &&
        !ctx->num_children && !m68k_ts_find(ctx, &target.host_task.task) &&
        !m68k_is_exec_task(ctx, task);
    if (!stopped)
        m68k_program_stop(ctx, TRUE);
    m68k_gil_release(ctx);

    {
        std::unique_lock<std::mutex> lk(g_event_mu);
        if (!g_event_cv.wait_for(lk, std::chrono::seconds(2), [&] { return done.load(); }))
        {
            std::fprintf(stderr, "FAIL: runner stayed in WaitPort on an empty %s port after RemTask\n",
                         native_port ? "native signal" : "68k");
            std::_Exit(EXIT_FAILURE);
        }
    }
    thread.join();
    check(parked && stopped && ctx->num_children == 0 && ctx->alive == holds &&
          !m68k_is_exec_task(ctx, task) && !m68k_read32(ctx, marker) &&
          !m68k_read32(ctx, marker + 4),
          (native_port) ? "RemTask ends the runner waiting on a native signal port"
                        : "RemTask ends the runner waiting on a 68k port");
    if (native_port)
        shadow_remove(ctx, port_addr);
    destroy_ctx_clean(ctx);
}

static std::atomic<bool> removal_loop_entered;

static void remote_remtask_loop()
{
    M68KEmuLibBase base = {};
    TestDomain domain;
    g_audio_gate.reset();
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &domain);
    ctx->eng_run = FALSE;
    removal_loop_entered = false;

    static const M68KThunkEntry thunks[] = {
        {318, [](M68KEmuContext *, void *) -> IPTR {
            publish_checkpoint(removal_loop_entered);
            return 0;
        }},
    };
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 330, thunks, 1, nullptr, 0);
    assert(ctx->m68k_sysbase);
    const ULONG task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    const ULONG count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
    // Announce entry, then ADDQ.L #1,count and branch back to ADDQ.
    const UWORD loop[] = {0x4EAE, 0xFEC2, 0x52B9, static_cast<UWORD>(count >> 16),
                          static_cast<UWORD>(count), 0x60F8};
    const ULONG entry = write_words(ctx, loop, std::size(loop));

    m68k_gil_obtain(ctx);
    ExecWorkerHarness target;
    target.bind(ctx, task, entry, 0, M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096);
    m68k_gil_release(ctx);
    std::atomic<bool> done{false};
    WorkerThread thread([&] {
        target.execute();
        publish_checkpoint(done);
    });
    wait_for_checkpoint([&] { return removal_loop_entered.load() || done.load(); });

    m68k_gil_obtain(ctx);
    wait_blocked_or_done(target.host_task, done);
    const ULONG before = m68k_read32(ctx, count);
    const bool queued = is_task_waiting(target.host_task, SIGF_M68KEMU) &&
                        m68k_read32(ctx, count) != 0;
    AROSMoira remover(ctx);
    remover.setA(1, task);
    engine_busy_thunk_RemTask(ctx, &remover);
    check(queued && !ctx->faulted && ctx->running && m68k_read32(ctx, count) == before &&
          !m68k_ts_find(ctx, &target.host_task.task) && !m68k_is_exec_task(ctx, task),
          "the looping runner unwinds from the lock queue before its next 68k instruction");
    if (m68k_is_exec_task(ctx, task))
        m68k_program_stop(ctx, TRUE);
    m68k_gil_release(ctx);
    thread.join();
    destroy_ctx_clean(ctx);
}

static void run_prestart_target(ExecWorkerHarness &target)
{
    HostTask *saved = tls_task;
    target.execute();
    tls_task = saved;
}

static void remote_remtask_peers(bool remove_remover)
{
    M68KEmuLibBase base = {};
    TestDomain domain;
    reset_host_task(main_host_task);
    auto *ctx = make_ctx(&base, &domain);
    const ULONG holds = ctx->alive;
    const M68KThunkEntry thunks[] = {{288, engine_busy_thunk_RemTask}};
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 294, thunks, 1, nullptr, 0);
    assert(ctx->m68k_sysbase);
    const ULONG task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    const ULONG remover = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
    const ULONG markers = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
    const auto code = removal_entries(ctx, RemovalWait::signal, task, markers, 1UL << 20);
    ExecWorkerHarness target, peer;

    m68k_gil_obtain(ctx);
    const ULONG target_stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096;
    target.bind(ctx, task, code.worker, code.final, target_stack);
    peer.bind(ctx, remover, code.caller, 0, M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096);
    peer.host_task.hold_delay_return = true;
    m68k_gil_release(ctx);

    WorkerThread thread([&] { peer.execute(); });
    const bool waiting = wait_for_delay(peer.host_task);
    m68k_gil_obtain(ctx);
    auto *run = static_cast<M68KExecTask *>(target.host_task.task.tc_UserData);
    check(waiting && run->stopped && run->removers == 1, "the first remover holds a runner pin");

    bool reached = false, two_pins = false;
    main_delay_ticks = 0;
    on_main_delay = [&] {
        if (main_delay_ticks != EXEC_REMOVE_WAIT_TICKS + 1)
            return;
        reached = true;
        if (remove_remover)
            resume_delay(peer.host_task);
        else
        {
            m68k_gil_obtain(ctx);
            two_pins = run->removers == 2;
            m68k_gil_release(ctx);
            run_prestart_target(target);
        }
    };
    AROSMoira cpu(ctx);
    cpu.setA(1, (remove_remover) ? remover : task);
    engine_busy_thunk_RemTask(ctx, &cpu);
    const bool survived = reached && !ctx->faulted && ctx->running;
    if (remove_remover)
        check(survived && !run->removers && run->stopped && ctx->num_children == 1 &&
              !m68k_is_exec_task(ctx, remover) && !m68k_read32(ctx, markers + 4),
              "removing a waiting remover drops its pin and leaves the original stop pending");
    else
        check(survived && two_pins && !m68k_is_exec_task(ctx, task) && ctx->num_children == 1,
              "two removers keep the same pre-start runner pinned until it can tear down");
    const bool target_pending = m68k_is_exec_task(ctx, task);
    if (remove_remover && m68k_is_exec_task(ctx, remover))
        m68k_program_stop(ctx, TRUE);
    m68k_gil_release(ctx);

    on_main_delay = {};
    if (target_pending && !remove_remover)
        run_prestart_target(target);
    resume_delay(peer.host_task);
    thread.join();
    if (target_pending && remove_remover)
        run_prestart_target(target);
    const ULONG expected_peer = (remove_remover) ? 0 : 1;
    check(!ctx->num_children && ctx->alive == holds && !m68k_is_exec_task(ctx, task) &&
          m68k_read32(ctx, markers + 4) == expected_peer && !m68k_read32(ctx, markers + 8),
          "the pins are released and only a surviving remover executes its next instruction");
    destroy_ctx_clean(ctx);
}

static void group12_mementry_cleanup()
{
    auto link_memlist = [](M68KEmuContext *ctx, ULONG task_addr, const std::vector<ULONG> &mls) {
        ULONG list = task_addr + M68K_TC_MEMENTRY;
        ULONG tail_addr = list + 4;
        if (mls.empty())
        {
            m68k_write32(ctx, list + 0, tail_addr);
            m68k_write32(ctx, list + 4, 0);
            m68k_write32(ctx, list + 8, list);
            return;
        }
        m68k_write32(ctx, list + 0, mls.front());
        m68k_write32(ctx, list + 4, 0);
        m68k_write32(ctx, list + 8, mls.back());
        for (size_t i = 0; i < mls.size(); ++i)
        {
            ULONG prev = (i == 0) ? list : mls[i - 1];
            ULONG succ = (i + 1 == mls.size()) ? tail_addr : mls[i + 1];
            m68k_write32(ctx, mls[i] + 0, succ);
            m68k_write32(ctx, mls[i] + 4, prev);
        }
    };

    /* Case 12a: Classic CreateTask() layout (AllocEntry with Task + stack on
       tc_MemEntry) created and ended in a 64-iteration loop across normal
       return, finalPC, and self RemTask(NULL) keeps
       the program's heap usage and host alloc table bounded. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        g_audio_gate.reset();
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        static const M68KThunkEntry exec_thunks[] = {
            {222, engine_busy_thunk_AllocEntry},
            {288, engine_busy_thunk_RemTask},
        };
        ULONG execbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 330, exec_thunks, 2, nullptr, 0);
        assert(execbase != 0);
        ctx->m68k_sysbase = execbase;

        ULONG final_count = M68KEmu_HeapAlloc(ctx, 4, MEMF_CLEAR);
        ULONG tmpl = M68KEmu_HeapAlloc(ctx, 32, MEMF_CLEAR);
        ULONG code = M68KEmu_HeapAlloc(ctx, 0xA0, MEMF_CLEAR);
        auto emit16 = [&](ULONG &p, UWORD w) { m68k_write16(ctx, p, w); p += 2; };
        auto emit32 = [&](ULONG &p, ULONG v) { emit16(p, UWORD(v >> 16)); emit16(p, UWORD(v)); };

        ULONG rts_pc = code;
        {
            ULONG p = rts_pc;
            emit16(p, 0x4E75);                           /* RTS */
        }
        ULONG final_pc = code + 0x10;
        {
            ULONG p = final_pc;
            emit16(p, 0x52B9); emit32(p, final_count);
            emit16(p, 0x4E75);
        }
        ULONG self_rem_pc = code + 0x30;
        {
            ULONG p = self_rem_pc;
            emit16(p, 0x93C9);                           /* SUBA.L A1,A1 (NULL) */
            emit16(p, 0x2C7C); emit32(p, execbase);
            emit16(p, 0x4EAE); emit16(p, 0xFEE0);        /* JSR -288(A6) [RemTask(NULL)] */
            emit16(p, 0x4E75);
        }
        /* AllocEntry template: 2 entries -> Task (92 bytes) + stack (4096 bytes). */
        m68k_write16(ctx, tmpl + 14, 2);
        m68k_write32(ctx, tmpl + 16, MEMF_PUBLIC | MEMF_CLEAR);
        m68k_write32(ctx, tmpl + 20, M68K_SIZEOF_TASK);
        m68k_write32(ctx, tmpl + 24, MEMF_ANY);
        m68k_write32(ctx, tmpl + 28, 4096);

        ULONG avail_before = M68KEmu_HeapAvail(ctx, MEMF_ANY);
        ULONG live_before = ctx->heap_alloc_live;
        bool heap_stayed_level = true;
        bool signal_refused_all = true;

        AROSMoira helper_cpu(ctx);
        for (unsigned iter = 0; iter < 64; ++iter)
        {
            helper_cpu.setA(0, tmpl);
            ULONG ml = static_cast<ULONG>(engine_busy_thunk_AllocEntry(ctx, &helper_cpu));
            assert(ml && !(ml & 0x80000000u));
            ULONG guest_task = m68k_read32(ctx, ml + 16);
            ULONG stack_lo = m68k_read32(ctx, ml + 24);
            assert(guest_task && stack_lo);
            link_memlist(ctx, guest_task, {ml});

            const unsigned mode = iter & 3u;
            const ULONG entry = mode < 2 ? rts_pc : self_rem_pc;
            const ULONG fin = mode == 1 ? final_pc : 0;

            m68k_gil_obtain(ctx);
            ExecWorkerHarness w;
            w.bind(ctx, guest_task, entry, fin, stack_lo + 4096);
            m68k_gil_release(ctx);

            WorkerThread tw([&] { w.execute(); });
            tw.join();

            if (M68KEmu_HeapAvail(ctx, MEMF_ANY) != avail_before ||
                ctx->heap_alloc_live != live_before)
                heap_stayed_level = false;

            /* Peer signalling old freed Task address must be refused. */
            helper_cpu.setA(1, guest_task);
            helper_cpu.setD(0, 1u << 21);
            thunk_exec_Signal(ctx, &helper_cpu);
            {
                std::lock_guard<std::mutex> lk(w.host_task.mu);
                if (w.host_task.signals & (1u << 21))
                    signal_refused_all = false;
            }
        }

        check(heap_stayed_level && M68KEmu_HeapAvail(ctx, MEMF_ANY) == avail_before &&
              ctx->heap_alloc_live == live_before && ctx->heap_alloc_cap == 256,
              "12a: 64-iteration CreateTask loop keeps heap avail, live count, and alloc table flat");
        check(m68k_read32(ctx, final_count) == 16 && signal_refused_all && !ctx->faulted,
              "12a: finalPC ran only for normal-return finalPC mode and peer Signal to freed Task stayed refused");
        destroy_ctx_clean(ctx);
    }

    /* Case 12b: Multi-MemList chain with Task inside ML1, duplicate block,
       AllocAbs block, and mixed valid/invalid entries frees every exact live
       block once while leaving unrelated/interior/wrong-size blocks intact. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        ULONG code = M68KEmu_HeapAlloc(ctx, 0x20, MEMF_CLEAR);
        m68k_write16(ctx, code, 0x4E75);
        ULONG keep_buf = M68KEmu_HeapAlloc(ctx, 256, MEMF_CLEAR);
        std::memset(ctx->mem + keep_buf, 0x5A, 256);
        /* Forge a plausible 8-byte heap header inside keep_buf at +24. */
        m68k_write32(ctx, keep_buf + 24, 0x00000048u);

        ULONG avail_before = M68KEmu_HeapAvail(ctx, MEMF_ANY);
        ULONG live_before = ctx->heap_alloc_live;

        ULONG guest_task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
        ULONG stack_lo = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR);
        ULONG extra1 = M68KEmu_HeapAlloc(ctx, 128, MEMF_CLEAR);
        ULONG probe_abs = M68KEmu_HeapAlloc(ctx, 64, MEMF_CLEAR);
        M68KEmu_HeapFree(ctx, probe_abs, 64);
        ULONG extra_abs = M68KEmu_HeapAllocAbs(ctx, 64, probe_abs);
        assert(extra_abs == probe_abs);

        /* ML1: 3 entries (Task, stack, extra1) -> 16 + 3*8 = 40 bytes. */
        ULONG ml1 = M68KEmu_HeapAlloc(ctx, 40, MEMF_CLEAR);
        m68k_write16(ctx, ml1 + 14, 3);
        m68k_write32(ctx, ml1 + 16, guest_task); m68k_write32(ctx, ml1 + 20, M68K_SIZEOF_TASK);
        m68k_write32(ctx, ml1 + 24, stack_lo);   m68k_write32(ctx, ml1 + 28, 4096);
        m68k_write32(ctx, ml1 + 32, extra1);     m68k_write32(ctx, ml1 + 36, 128);

        /* ML2: 6 entries (dup extra1, extra_abs, interior keep_buf+32, wrong-size
           keep_buf 128, out-of-heap 0xDEAD0000, zero entry) -> 16 + 6*8 = 64 bytes. */
        ULONG ml2 = M68KEmu_HeapAlloc(ctx, 64, MEMF_CLEAR);
        m68k_write16(ctx, ml2 + 14, 6);
        m68k_write32(ctx, ml2 + 16, extra1);        m68k_write32(ctx, ml2 + 20, 128);
        m68k_write32(ctx, ml2 + 24, extra_abs);     m68k_write32(ctx, ml2 + 28, 64);
        m68k_write32(ctx, ml2 + 32, keep_buf + 32); m68k_write32(ctx, ml2 + 36, 64);
        m68k_write32(ctx, ml2 + 40, keep_buf);      m68k_write32(ctx, ml2 + 44, 128);
        m68k_write32(ctx, ml2 + 48, 0xDEAD0000u);   m68k_write32(ctx, ml2 + 52, 64);
        m68k_write32(ctx, ml2 + 56, 0);             m68k_write32(ctx, ml2 + 60, 0);

        link_memlist(ctx, guest_task, {ml1, ml2});

        m68k_gil_obtain(ctx);
        ExecWorkerHarness w;
        w.bind(ctx, guest_task, code, 0, stack_lo + 4096);
        m68k_gil_release(ctx);
        WorkerThread tw([&] { w.execute(); });
        tw.join();

        check(M68KEmu_HeapAvail(ctx, MEMF_ANY) == avail_before &&
              ctx->heap_alloc_live == live_before &&
              M68KEmu_HeapIsExact(ctx, keep_buf, 256) &&
              ctx->mem[keep_buf] == 0x5A && ctx->mem[keep_buf + 255] == 0x5A &&
              !ctx->faulted,
              "12b: multi-MemList freed exact live blocks (incl. AllocAbs, dedup) and skipped interior/wrong-size/OOB entries");
        destroy_ctx_clean(ctx);
    }

    /* Case 12c: Hostile / forged tc_MemEntry lists (bad lh_Tail, OOB head,
       misaligned node, forged interior MemList with fake heap chunk header,
       forged ml_NumEntries, self-loop, 2-node cycle, OOB succ, >64 chain)
       must free zero bytes and never crash. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        ULONG code = M68KEmu_HeapAlloc(ctx, 0x20, MEMF_CLEAR);
        m68k_write16(ctx, code, 0x4E75);
        ULONG guest_task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
        ULONG victim = M68KEmu_HeapAlloc(ctx, 256, MEMF_CLEAR);
        ULONG buf = M68KEmu_HeapAlloc(ctx, 512, MEMF_CLEAR);
        ULONG real_ml = M68KEmu_HeapAlloc(ctx, 32, MEMF_CLEAR);
        ULONG real_ml2 = M68KEmu_HeapAlloc(ctx, 32, MEMF_CLEAR);
        std::vector<ULONG> long_chain;
        for (int i = 0; i < 70; ++i)
        {
            ULONG m = M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR);
            m68k_write16(ctx, m + 14, 0);
            long_chain.push_back(m);
        }

        auto run_and_verify_unchanged =
            [&, sp = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR) + 4096](const char *label) {
            ULONG avail0 = M68KEmu_HeapAvail(ctx, MEMF_ANY);
            ULONG live0 = ctx->heap_alloc_live;
            m68k_gil_obtain(ctx);
            ExecWorkerHarness w;
            w.bind(ctx, guest_task, code, 0, sp);
            m68k_gil_release(ctx);
            WorkerThread tw([&] { w.execute(); });
            tw.join();
            check(M68KEmu_HeapAvail(ctx, MEMF_ANY) == avail0 &&
                  ctx->heap_alloc_live == live0 &&
                  M68KEmu_HeapIsExact(ctx, victim, 256) &&
                  M68KEmu_HeapIsExact(ctx, buf, 512) &&
                  !ctx->faulted,
                  label);
        };

        ULONG list = guest_task + M68K_TC_MEMENTRY;

        /* 1. Non-zero lh_Tail */
        link_memlist(ctx, guest_task, {real_ml});
        m68k_write16(ctx, real_ml + 14, 2);
        m68k_write32(ctx, real_ml + 16, victim); m68k_write32(ctx, real_ml + 20, 256);
        m68k_write32(ctx, list + 4, 0x1234u);
        run_and_verify_unchanged("12c: non-zero lh_Tail frees nothing");

        /* 2. Out-of-bounds lh_Head */
        m68k_write32(ctx, list + 0, 0xFFFFFFF0u);
        m68k_write32(ctx, list + 4, 0);
        m68k_write32(ctx, list + 8, real_ml);
        run_and_verify_unchanged("12c: out-of-bounds lh_Head frees nothing and does not crash");

        /* 3. Misaligned MemList pointer */
        m68k_write32(ctx, list + 0, real_ml | 1u);
        m68k_write32(ctx, list + 4, 0);
        m68k_write32(ctx, list + 8, real_ml | 1u);
        run_and_verify_unchanged("12c: misaligned MemList frees nothing");

        /* 4. Forged interior MemList inside buf with fake 8-byte chunk header */
        ULONG fake_ml = buf + 32;
        m68k_write32(ctx, fake_ml - M68KEMU_HEAP_HDR, 32 + M68KEMU_HEAP_HDR);
        m68k_write16(ctx, fake_ml + 14, 2);
        m68k_write32(ctx, fake_ml + 16, victim); m68k_write32(ctx, fake_ml + 20, 256);
        m68k_write32(ctx, fake_ml + 24, 0);      m68k_write32(ctx, fake_ml + 28, 0);
        link_memlist(ctx, guest_task, {fake_ml});
        run_and_verify_unchanged("12c: forged interior MemList with fake heap header frees nothing");

        /* 5. Forged ml_NumEntries (50 and 0xFFFF) on real 32-byte MemList */
        link_memlist(ctx, guest_task, {real_ml});
        m68k_write16(ctx, real_ml + 14, 50);
        run_and_verify_unchanged("12c: forged ml_NumEntries=50 frees nothing");
        m68k_write16(ctx, real_ml + 14, 0xFFFF);
        run_and_verify_unchanged("12c: forged ml_NumEntries=0xFFFF frees nothing");

        /* 6. Self-loop, 2-node cycle, and OOB ln_Succ */
        m68k_write16(ctx, real_ml + 14, 2);
        m68k_write16(ctx, real_ml2 + 14, 2);
        m68k_write32(ctx, real_ml2 + 16, victim); m68k_write32(ctx, real_ml2 + 20, 256);
        link_memlist(ctx, guest_task, {real_ml});
        m68k_write32(ctx, real_ml + 0, real_ml);
        run_and_verify_unchanged("12c: self-looping tc_MemEntry frees nothing");

        link_memlist(ctx, guest_task, {real_ml, real_ml2});
        m68k_write32(ctx, real_ml2 + 0, real_ml);
        run_and_verify_unchanged("12c: 2-node cyclic tc_MemEntry frees nothing");

        link_memlist(ctx, guest_task, {real_ml});
        m68k_write32(ctx, real_ml + 0, 0xDEADBEEFu);
        run_and_verify_unchanged("12c: out-of-bounds ln_Succ frees nothing");

        /* 7. Over-bound chain (> 64 MemLists) */
        link_memlist(ctx, guest_task, long_chain);
        run_and_verify_unchanged("12c: over-bound 70-node MemList chain is bounded and frees nothing");

        destroy_ctx_clean(ctx);
    }

    /* Case 12d: Peer Signal() to a freed Task address (including after a
       MsgPort shadow reuses that address) remains refused. */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        ULONG code = M68KEmu_HeapAlloc(ctx, 0x20, MEMF_CLEAR);
        m68k_write16(ctx, code, 0x4E75);
        ULONG guest_task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
        ULONG stack_lo = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR);
        ULONG ml = M68KEmu_HeapAlloc(ctx, 32, MEMF_CLEAR);
        m68k_write16(ctx, ml + 14, 2);
        m68k_write32(ctx, ml + 16, guest_task); m68k_write32(ctx, ml + 20, M68K_SIZEOF_TASK);
        m68k_write32(ctx, ml + 24, stack_lo);   m68k_write32(ctx, ml + 28, 4096);
        link_memlist(ctx, guest_task, {ml});

        m68k_gil_obtain(ctx);
        ExecWorkerHarness w;
        w.bind(ctx, guest_task, code, 0, stack_lo + 4096);
        m68k_gil_release(ctx);
        WorkerThread tw([&] { w.execute(); });
        tw.join();

        check(!M68KEmu_HeapIsExact(ctx, guest_task, M68K_SIZEOF_TASK) &&
              !m68k_is_exec_task(ctx, guest_task),
              "12d: Task block freed and shadow removed on exit");

        /* Register a non-Task shadow reusing the exact freed Task address. */
        int fake_port = 0;
        UWORD idx = ctx->num_shadows++;
        std::memset(&ctx->shadow_map[idx], 0, sizeof(ctx->shadow_map[idx]));
        ctx->shadow_map[idx].m68k_addr = guest_task;
        ctx->shadow_map[idx].native_ptr = &fake_port;
        ctx->shadow_map[idx].type = 99;
        ctx->shadow_map[idx].exec_task = FALSE;

        AROSMoira peer_cpu(ctx);
        peer_cpu.setA(1, guest_task);
        peer_cpu.setD(0, 1u << 22);
        thunk_exec_Signal(ctx, &peer_cpu);

        ULONG sigs = 0;
        {
            std::lock_guard<std::mutex> lk(w.host_task.mu);
            sigs = w.host_task.signals;
        }
        check(sigs == 0 && !ctx->faulted,
              "12d: peer Signal() to freed and reused Task address is refused");
        destroy_ctx_clean(ctx);
    }

    /* Case 12e: CreateTask() stack-embedded MsgPort reused across two
       iterations. Iteration 1 allocates Task + stack via AllocEntry, builds a
       MsgPort on its stack, creates a native port twin via m68k_port_twin(),
       and exits (tc_MemEntry frees the stack, triggering
       m68k_port_twins_freed()). Iteration 2 reuses the exact same stack block
       and port offset with a new signal bit; a device reply to the twin must
       wake Worker 2 and never signal dead Worker 1. Depends on the port-twin
       heap-free fix underneath. */
    {
        static std::atomic<struct MsgPort *> g_opened_twin{nullptr};
        auto thunk_open_stack_port = [](struct M68KEmuContext *c, void *cpu) -> IPTR {
            ULONG mport = M68KEmu_GetA(cpu, 0);
            BOOL own = FALSE;
            struct MsgPort *tw = m68k_port_twin(c, mport, &own);
            g_opened_twin.store(tw, std::memory_order_release);
            return tw ? 1 : 0;
        };

        M68KEmuLibBase base = {};
        TestDomain d;
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        static const M68KThunkEntry exec_thunks[] = {
            {222, engine_busy_thunk_AllocEntry},
            {318, engine_busy_thunk_Wait},
        };
        static const M68KThunkEntry dev_thunks[] = {
            {6, thunk_open_stack_port},
        };
        ULONG execbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 330, exec_thunks, 2, nullptr, 0);
        ULONG devbase = M68KEmu_SetupLibBase(ctx, 1, "stackdev.library", 12, dev_thunks, 1, nullptr, 0);
        assert(execbase && devbase);
        ctx->m68k_sysbase = execbase;

        ULONG tmpl = M68KEmu_HeapAlloc(ctx, 32, MEMF_CLEAR);
        ULONG code = M68KEmu_HeapAlloc(ctx, 0x80, MEMF_CLEAR);
        ULONG w2_woke = M68KEmu_HeapAlloc(ctx, 8, MEMF_CLEAR);
        ULONG port_slot = w2_woke + 4;
        m68k_write16(ctx, tmpl + 14, 2);
        m68k_write32(ctx, tmpl + 16, MEMF_PUBLIC | MEMF_CLEAR);
        m68k_write32(ctx, tmpl + 20, M68K_SIZEOF_TASK);
        m68k_write32(ctx, tmpl + 24, MEMF_ANY | MEMF_CLEAR);
        m68k_write32(ctx, tmpl + 28, 4096);

        auto emit16 = [&](ULONG &p, UWORD w) { m68k_write16(ctx, p, w); p += 2; };
        auto emit32 = [&](ULONG &p, ULONG v) { emit16(p, UWORD(v >> 16)); emit16(p, UWORD(v)); };

        /* Worker 1 code: MOVEA.L port_slot,A0; JSR -6(devbase); RTS. */
        ULONG w1_pc = code;
        {
            ULONG p = w1_pc;
            emit16(p, 0x2079); emit32(p, port_slot);/* MOVEA.L (port_slot).L,A0 */
            emit16(p, 0x2C7C); emit32(p, devbase);
            emit16(p, 0x4EAE); emit16(p, 0xFFFA);   /* JSR -6(A6) [open_stack_port] */
            emit16(p, 0x4E75);                      /* RTS */
        }
        /* Worker 2 code: MOVEA.L port_slot,A0; JSR -6(devbase);
           MOVE.L #(1<<23),D0; JSR -318(execbase) [Wait]; ADDQ.L #1,w2_woke; RTS. */
        ULONG w2_pc = code + 0x20;
        {
            ULONG p = w2_pc;
            emit16(p, 0x2079); emit32(p, port_slot);/* MOVEA.L (port_slot).L,A0 */
            emit16(p, 0x2C7C); emit32(p, devbase);
            emit16(p, 0x4EAE); emit16(p, 0xFFFA);   /* JSR -6(A6) [open_stack_port] */
            emit16(p, 0x203C); emit32(p, 1u << 23); /* MOVE.L #(1<<23),D0 */
            emit16(p, 0x2C7C); emit32(p, execbase);
            emit16(p, 0x4EAE); emit16(p, 0xFEC2);   /* JSR -318(A6) [Wait] */
            emit16(p, 0x52B9); emit32(p, w2_woke);
            emit16(p, 0x4E75);                      /* RTS */
        }

        ULONG avail_before = M68KEmu_HeapAvail(ctx, MEMF_ANY);
        ULONG live_before = ctx->heap_alloc_live;
        AROSMoira helper_cpu(ctx);

        /* Iteration 1: Worker 1 places MsgPort at stack1 + 256 (sigbit 19). */
        helper_cpu.setA(0, tmpl);
        ULONG ml1 = static_cast<ULONG>(engine_busy_thunk_AllocEntry(ctx, &helper_cpu));
        assert(ml1 && !(ml1 & 0x80000000u));
        ULONG task1 = m68k_read32(ctx, ml1 + 16);
        ULONG stack1 = m68k_read32(ctx, ml1 + 24);
        ULONG port1 = stack1 + 256;
        ctx->mem[port1 + 8] = NT_MSGPORT;
        ctx->mem[port1 + 14] = PA_SIGNAL;
        ctx->mem[port1 + 15] = 19;
        link_memlist(ctx, task1, {ml1});
        m68k_write32(ctx, port_slot, port1);

        g_opened_twin.store(nullptr, std::memory_order_release);
        m68k_gil_obtain(ctx);
        ExecWorkerHarness w1;
        w1.bind(ctx, task1, w1_pc, 0, stack1 + 4096);
        m68k_gil_release(ctx);
        WorkerThread tw1([&] { w1.execute(); });
        tw1.join();

        struct MsgPort *twin1 = g_opened_twin.load(std::memory_order_acquire);
        bool twin1_disarmed = twin1 && twin1->mp_Flags == PA_IGNORE &&
                              twin1->mp_SigTask == nullptr &&
                              shadow_lookup(ctx, port1) == nullptr;
        {
            std::lock_guard<std::mutex> lk(w1.host_task.mu);
            w1.host_task.signals = 0;
        }

        /* Iteration 2: AllocEntry reuses the exact same stack block for Worker 2. */
        helper_cpu.setA(0, tmpl);
        ULONG ml2 = static_cast<ULONG>(engine_busy_thunk_AllocEntry(ctx, &helper_cpu));
        assert(ml2 && !(ml2 & 0x80000000u));
        ULONG task2 = m68k_read32(ctx, ml2 + 16);
        ULONG stack2 = m68k_read32(ctx, ml2 + 24);
        ULONG port2 = stack2 + 256;
        ctx->mem[port2 + 8] = NT_MSGPORT;
        ctx->mem[port2 + 14] = PA_SIGNAL;
        ctx->mem[port2 + 15] = 23;
        link_memlist(ctx, task2, {ml2});
        m68k_write32(ctx, port_slot, port2);

        g_opened_twin.store(nullptr, std::memory_order_release);
        m68k_gil_obtain(ctx);
        ExecWorkerHarness w2;
        w2.bind(ctx, task2, w2_pc, 0, stack2 + 4096);
        m68k_gil_release(ctx);

        std::atomic<bool> w2_done{false};
        WorkerThread tw2([&] {
            w2.execute();
            publish_checkpoint(w2_done);
        });
        wait_blocked_or_done(w2.host_task, w2_done, 1, 1u << 23);

        struct MsgPort *twin2 = g_opened_twin.load(std::memory_order_acquire);
        bool twin2_fresh = twin2 && twin2 != twin1 &&
                           twin2->mp_Flags == PA_SIGNAL &&
                           twin2->mp_SigTask == &w2.host_task.task &&
                           twin2->mp_SigBit == 23;
        /* Simulate device ReplyMsg() on twin2: signals twin2->mp_SigTask. */
        if (twin2 && (twin2->mp_Flags & PF_ACTION) == PA_SIGNAL && twin2->mp_SigTask)
            engine_busy_signal(static_cast<struct Task *>(twin2->mp_SigTask),
                               1UL << (twin2->mp_SigBit & 31));
        if (!twin2_fresh)
        {
            /* Avoid hanging in RED probes when twin2 still names dead Worker 1. */
            engine_busy_signal(&w2.host_task.task, 1u << 23);
        }
        tw2.join();

        ULONG w1_dead_sigs = 0;
        {
            std::lock_guard<std::mutex> lk(w1.host_task.mu);
            w1_dead_sigs = w1.host_task.signals;
        }
        check(stack2 == stack1 && port2 == port1 &&
              twin1_disarmed && twin2_fresh &&
              w1_dead_sigs == 0 && m68k_read32(ctx, w2_woke) == 1 &&
              M68KEmu_HeapAvail(ctx, MEMF_ANY) == avail_before &&
              ctx->heap_alloc_live == live_before && !ctx->faulted,
              "12e: CreateTask stack MsgPort reused across two iterations wakes Worker 2 and sends zero signals to dead Worker 1");
        destroy_ctx_clean(ctx);
    }

    /* Case 12f: Per-list MemList rejection (invalid MemList skipped while
       other valid MemLists on a structurally valid Exec List are still freed)
       and 512-span cap (frees first 512 spans on a valid list; still aborts
       freeing anything if structural linkage fails after the cap). */
    {
        M68KEmuLibBase base = {};
        TestDomain d;
        reset_host_task(main_host_task);
        auto *ctx = make_ctx(&base, &d);

        ULONG code = M68KEmu_HeapAlloc(ctx, 0x20, MEMF_CLEAR);
        m68k_write16(ctx, code, 0x4E75);
        ULONG victim = M68KEmu_HeapAlloc(ctx, 256, MEMF_CLEAR);
        ULONG buf = M68KEmu_HeapAlloc(ctx, 512, MEMF_CLEAR);
        std::memset(ctx->mem + victim, 0x3C, 256);

        /* Subcase 12f-1: {forged interior MemList inside buf, valid MemList}
           linked cleanly on tc_MemEntry. */
        ULONG avail_base = M68KEmu_HeapAvail(ctx, MEMF_ANY);
        ULONG live_base = ctx->heap_alloc_live;
        ULONG guest_task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
        ULONG stack_lo = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR);
        ULONG extra_ok = M68KEmu_HeapAlloc(ctx, 128, MEMF_CLEAR);
        ULONG good_ml = M68KEmu_HeapAlloc(ctx, 40, MEMF_CLEAR);
        m68k_write16(ctx, good_ml + 14, 3);
        m68k_write32(ctx, good_ml + 16, guest_task); m68k_write32(ctx, good_ml + 20, M68K_SIZEOF_TASK);
        m68k_write32(ctx, good_ml + 24, stack_lo);   m68k_write32(ctx, good_ml + 28, 4096);
        m68k_write32(ctx, good_ml + 32, extra_ok);   m68k_write32(ctx, good_ml + 36, 128);

        ULONG bad_ml = buf + 32;
        m68k_write32(ctx, bad_ml - 8, 32u);
        m68k_write16(ctx, bad_ml + 14, 1);
        m68k_write32(ctx, bad_ml + 16, victim);      m68k_write32(ctx, bad_ml + 20, 256);

        link_memlist(ctx, guest_task, {bad_ml, good_ml});
        {
            m68k_gil_obtain(ctx);
            ExecWorkerHarness w;
            w.bind(ctx, guest_task, code, 0, stack_lo + 4096);
            m68k_gil_release(ctx);
            WorkerThread tw([&] { w.execute(); });
            tw.join();
        }
        check(M68KEmu_HeapAvail(ctx, MEMF_ANY) == avail_base &&
              ctx->heap_alloc_live == live_base &&
              M68KEmu_HeapIsExact(ctx, victim, 256) &&
              M68KEmu_HeapIsExact(ctx, buf, 512) &&
              ctx->mem[victim] == 0x3C && !ctx->faulted,
              "12f: forged interior MemList is skipped per-list while sibling valid MemList frees cleanly");

        /* Subcase 12f-2: 3 valid MemLists holding 520 exact live 16-byte blocks
           (523 total spans > 512 cap). First with broken lh_TailPred (must free
           0 blocks even though cap was hit earlier), then valid list (must free
           exactly 512 spans and leave the overflow 11 spans live). */
        ULONG cap_task = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_TASK, MEMF_CLEAR);
        ULONG cap_stack = M68KEmu_HeapAlloc(ctx, 4096, MEMF_CLEAR);
        std::vector<ULONG> blocks;
        blocks.reserve(520);
        for (int i = 0; i < 520; ++i)
            blocks.push_back(M68KEmu_HeapAlloc(ctx, 16, MEMF_CLEAR));
        auto make_ml = [&](int start, int count) {
            ULONG m = M68KEmu_HeapAlloc(ctx, 16u + static_cast<ULONG>(count) * 8u, MEMF_CLEAR);
            m68k_write16(ctx, m + 14, static_cast<UWORD>(count));
            for (int i = 0; i < count; ++i)
            {
                m68k_write32(ctx, m + 16u + i * 8u, blocks[start + i]);
                m68k_write32(ctx, m + 20u + i * 8u, 16u);
            }
            return m;
        };
        ULONG mlA = make_ml(0, 200);
        ULONG mlB = make_ml(200, 200);
        ULONG mlC = make_ml(400, 120);
        link_memlist(ctx, cap_task, {mlA, mlB, mlC});

        /* Corrupt lh_TailPred so list linkage fails at the end after span cap. */
        m68k_write32(ctx, cap_task + M68K_TC_MEMENTRY + 8, mlB);
        ULONG live_before_cap = ctx->heap_alloc_live;
        {
            m68k_gil_obtain(ctx);
            ExecWorkerHarness w;
            w.bind(ctx, cap_task, code, 0, cap_stack + 4096);
            m68k_gil_release(ctx);
            WorkerThread tw([&] { w.execute(); });
            tw.join();
        }
        check(ctx->heap_alloc_live == live_before_cap && !ctx->faulted,
              "12f: structural list corruption after 512-span cap still aborts and frees zero blocks");

        /* Restore valid lh_TailPred: exactly 512 spans freed, 11 overflow spans kept live. */
        m68k_write32(ctx, cap_task + M68K_TC_MEMENTRY + 8, mlC);
        {
            m68k_gil_obtain(ctx);
            ExecWorkerHarness w;
            w.bind(ctx, cap_task, code, 0, cap_stack + 4096);
            m68k_gil_release(ctx);
            WorkerThread tw([&] { w.execute(); });
            tw.join();
        }
        ULONG freed_spans = live_before_cap - ctx->heap_alloc_live;
        check(freed_spans == 512 &&
              !M68KEmu_HeapIsExact(ctx, mlA, 16u + 200u * 8u) &&
              !M68KEmu_HeapIsExact(ctx, mlB, 16u + 200u * 8u) &&
              M68KEmu_HeapIsExact(ctx, mlC, 16u + 120u * 8u) &&
              !ctx->faulted,
              "12f: valid >512-span tc_MemEntry frees first 512 validated spans and leaves overflow spans intact");
        destroy_ctx_clean(ctx);
    }

    finish_group("group12 AddTask tc_MemEntry cleanup");
}

static void check_task_callback(bool orphan)
{
    M68KEmuLibBase base = {};
    M68KEmuContext *ctx = M68KEmu_CreateContext(&base);
    assert(ctx);
    const UWORD code[] = {0x702A, 0x4E75};  /* MOVEQ #42,D0; RTS */
    const ULONG entry = write_words(ctx, code, sizeof(code) / sizeof(*code));
    assert(entry);
    HostTask occupied;
    m68k_gil_init(ctx);
    ctx->running = FALSE;
    if (orphan)
    {
        /* Exhaust the slot allocator double with no first task bound. */
        for (auto &slot : ctx->tasks)
            slot.task = &occupied.task;
        ctx->orphan.running = TRUE;
    }
    else
    {
        m68k_ts_main(ctx);
        m68k_gil_obtain(ctx);
        m68k_ts_drop(ctx);
        m68k_process_forget(ctx, FindTask(NULL));
        m68k_gil_release(ctx);
        ctx->tasks[1].task = FindTask(NULL);
        ctx->tasks[1].running = TRUE;
    }

    m68k_gil_obtain(ctx);
    const ULONG regs[15] = {};
    {
        AROSMoira outer(ctx);
        outer.setSR(0x2000);
        outer.setA(7, ctx->stack_top);
        check(outer.engCanRun(), (orphan) ? "engine accepts the running orphan state" :
              "engine accepts the running process at the old first-task address");
        check(M68KEmu_Call68k(ctx, &outer, entry, regs) == 42,
              (orphan) ? "nested callback runs in the orphan state" :
              "nested callback runs on the process at the old first-task address");
    }
    if (orphan)
        M68KEmu_FreeNestCpus(ctx, &ctx->orphan);
    else
        m68k_ts_drop(ctx);
    m68k_gil_release(ctx);
    M68KEmu_DestroyContext(ctx);
}

int main()
{
    group1_fpu_callbacks();
    group2_peer_linef();
    group3_forbid_disable();
    group4_fault_and_stop();
    group5_fpu_step_dmacon();
    group5b_deferred_interrupts();
    group5c_irq_owner_yield();
    group5d_eng_waiter_handoff();
    group6_int_callback();
    group7_child_start();
    group8_fpu_reset_and_retry();
    group9_abandoned_irq_in_service();
    group10_addtask_engine_and_irq();
    fault_wakes_quiet_wait();
    addtask_delay_returns();
    remote_remtask_wait(RemovalWait::signal);
    remote_remtask_wait(RemovalWait::timer);
    remote_remtask_wait(RemovalWait::callback);
    remote_remtask_wait(RemovalWait::orphan_callback);
    remote_remtask_wait(RemovalWait::native_io);
    remote_remtask_wait(RemovalWait::native_timeout);
    remote_remtask_wait(RemovalWait::orphan_timeout);
    remote_remtask_wait(RemovalWait::second_native);
    remote_remtask_wait(RemovalWait::fallback);
    remote_remtask_waitport(false);
    remote_remtask_waitport(true);
    remote_remtask_loop();
    remote_remtask_peers(false);
    remote_remtask_peers(true);
    group12_mementry_cleanup();
    check_task_callback(false);
    check_task_callback(true);
    finish_group("First task address reuse and orphan state");
    std::printf("engine busy total: %u checks, %u failed\n", g_total_checks, g_total_failures);
    return g_total_failures ? 1 : 0;
}
