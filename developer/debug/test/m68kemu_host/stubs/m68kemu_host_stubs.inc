/* Definitions for what m68kemu_memory.c reaches outside itself; the host
   tests have no tasks, shadows, screens, sound or log. Included after
   m68kemu_intern.h by each test. */
#include <proto/alib.h>
#include <proto/exec.h>
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"
static struct ExecBase SysBase_storage = {};
struct ExecBase *SysBase_stub = &SysBase_storage;
static char host_task_storage;
struct Task *m68kemu_host_task = (struct Task *)&host_task_storage;
extern "C" {
#ifndef M68KEMU_HOST_WITH_MOIRA
void  M68KEmu_FreeNestCpus(struct M68KEmuContext *, struct M68KTaskState *) {}
void  m68k_chipset_close(struct M68KEmuContext *) {}
void  m68k_paula_free(struct M68KEmuContext *) {}
#endif
void  m68k_publish_screens(struct M68KEmuContext *, ULONG, struct Library *) {}
void  m68k_publish_gfxbase(struct M68KEmuContext *, ULONG, struct Library *) {}
void  m68k_publish_base(struct M68KEmuContext *, ULONG, const char *) {}
#ifndef M68KEMU_HOST_CUSTOM_TASK_REMOVED
BOOL  m68k_task_removed(struct M68KEmuContext *) { return FALSE; }
#endif
void  m68k_log(struct M68KEmuContext *, const char *, ...) {}
ULONG m68k_bptr_out(struct M68KEmuContext *, BPTR b) { return (ULONG)(IPTR)b; }
#ifndef M68KEMU_HOST_CUSTOM_GIL
void  m68k_gil_init(struct M68KEmuContext *) {}
#endif
void  m68k_context_hold(struct M68KEmuContext *) {}
void  m68k_boopsi_cleanup(struct M68KEmuContext *) {}
void  m68k_audio_cleanup(struct M68KEmuContext *) {}
BOOL  m68k_devices_busy(const struct M68KEmuContext *) { return FALSE; }
void  m68k_devices_cleanup(struct M68KEmuContext *) {}
void  m68k_input_init(struct M68KEmuContext *) {}
void  m68k_input_cleanup(struct M68KEmuContext *) {}
void  m68k_asl_cleanup(struct M68KEmuContext *) {}
void  M68KEmu_GuestObjectsFreed(struct M68KEmuContext *, ULONG, ULONG) {}
void  m68k_own_rps_freed(struct M68KEmuContext *, ULONG, ULONG) {}
void  m68k_own_rps_cleanup(struct M68KEmuContext *) {}
void  m68k_gfxbase_cleanup(struct M68KEmuContext *) {}
#ifndef M68KEMU_HOST_CUSTOM_PORT_TWINS
void  m68k_port_twins_freed(struct M68KEmuContext *, ULONG, ULONG) {}
void  m68k_port_twins_cleanup(struct M68KEmuContext *) {}
#endif
void  m68k_bitmap_cleanup(struct M68KEmuContext *) {}
void  m68k_sysrequest_cleanup(struct M68KEmuContext *) {}
void  m68k_pens_cleanup(struct M68KEmuContext *) {}
void  m68k_pubscreen_list_release(struct M68KEmuContext *) {}
void  m68k_iffparse_cleanup(struct M68KEmuContext *) {}
/* no math libraries here: M68KEmu_SetupLibBase() finds none of its own */
const struct M68KLibThunkSet m68kemu_math_libs[] = { { NULL, NULL, 0 } };
const ULONG m68kemu_math_libs_count = 0;
/* the optional engine: m68kemu_engine.c is not built here. A test that
   wants one sets eng_ops and eng_domain itself; these two do for it what
   that file does. */
void  m68k_engine_invalidate(struct M68KEmuContext *ctx)
{
    if (ctx->eng_active)
        ctx->eng_invalidate_pending = TRUE;
    else if (ctx->eng_domain)
        ctx->eng_ops->invalidate(ctx->eng_domain, 0, M68KENG_INVALIDATE_ALL);
}
void  m68k_engine_close(struct M68KEmuContext *ctx)
{
    /* a CPU of the program is still there: the engine keeps its domain and
       the context its memory, as in the library */
    if (ctx->eng_domain && ctx->eng_ops->domain_destroy(ctx->eng_domain) != M68KENG_OK)
        ctx->eng_kept = TRUE;
    ctx->eng_domain = nullptr;
    ctx->eng_ops = nullptr;
    ctx->eng_run = FALSE;
}
}
ULONG shadow_register(struct M68KEmuContext *, ULONG, void *, UWORD) { return 0; }
void  shadow_sync(struct M68KEmuContext *, const struct M68KStructLayout *, ULONG, void *) {}
const struct M68KStructLayout *shadow_find_layout(const char *) { return nullptr; }
#ifdef M68KEMU_HOST_WITH_MOIRA
#ifndef M68KEMU_HOST_CUSTOM_IO
static ULONG Wait(ULONG) { std::abort(); }
static void Signal(struct Task *, ULONG) { std::abort(); }
#endif
/* Run the real register decoder with host substitutes for native I/O. */
#include "m68kemu_chipset.c"

#ifndef M68KEMU_HOST_CUSTOM_IO
struct MsgPort *CreateMsgPort() { return nullptr; }
void DeleteMsgPort(struct MsgPort *) {}
struct IORequest *CreateIORequest(struct MsgPort *, ULONG) { return nullptr; }
void DeleteIORequest(struct IORequest *) {}
LONG OpenDevice(CONST_STRPTR, ULONG, struct IORequest *, ULONG) { return -1; }
void CloseDevice(struct IORequest *) {}
struct IORequest *CheckIO(struct IORequest *io) { return io; }
void AbortIO(struct IORequest *) {}
void WaitIO(struct IORequest *) {}
void BeginIO(struct IORequest *) {}
void SendIO(struct IORequest *) {}
void DoIO(struct IORequest *) {}
struct Message *GetMsg(struct MsgPort *) { return nullptr; }
ULONG m68kemu_host_read_eclock(struct Device *, struct EClockVal *value)
{
    *value = {};
    return 0;
}
#endif

/* The CPU driver's host hooks. */
extern "C" {
#ifndef M68KEMU_HOST_CUSTOM_INPUT_PUTMSG
BOOL m68k_input_putmsg(struct M68KEmuContext *, ULONG, ULONG) { return FALSE; }
#endif
#ifndef M68KEMU_HOST_CUSTOM_TASK_STATE
struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx) { return &ctx->orphan; }
struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    return task == FindTask(NULL) ? &ctx->orphan : nullptr;
}
void  m68k_ts_main(struct M68KEmuContext *) {}
void  m68k_chipset_wake_waiters(struct M68KEmuContext *) {}
#endif
#ifndef M68KEMU_HOST_CUSTOM_TASK_SHADOW
ULONG m68k_task_shadow(struct M68KEmuContext *ctx, struct Task *task)
{
    return (task && task == ctx->emu_task) ? ctx->m68k_proc : 0;
}
#endif
#ifndef M68KEMU_HOST_CUSTOM_PROCESS_OF
ULONG m68k_process_of(struct M68KEmuContext *, struct Task *) { return 0; }
void  m68k_task_stack(struct M68KEmuContext *, ULONG, struct Task *) {}
#endif
#ifndef M68KEMU_HOST_CUSTOM_TS_DROP
void  m68k_ts_drop(struct M68KEmuContext *) {}
#endif
void  m68k_input_task_end(struct M68KEmuContext *) {}
#ifndef M68KEMU_HOST_CUSTOM_PROGRAM_STOP
void  m68k_program_stop(struct M68KEmuContext *ctx, BOOL fault)
{
    ctx->running = FALSE;
    if (fault)
        ctx->faulted = TRUE;
}
#endif
#ifndef M68KEMU_HOST_CUSTOM_GIL
/* the program lock has an owner, so that a slice without it is refused */
void  m68k_gil_obtain(struct M68KEmuContext *ctx) { ctx->gil.owner = FindTask(NULL); }
void  m68k_gil_release(struct M68KEmuContext *ctx) { ctx->gil.owner = nullptr; }
void  m68k_gil_release_wait(struct M68KEmuContext *ctx) { m68k_gil_release(ctx); }
void  m68k_gil_yield(struct M68KEmuContext *) {}
BOOL  m68k_eng_wait_idle(struct M68KEmuContext *ctx)
{
    return __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == FindTask(NULL) &&
        !ctx->eng_active && !ctx->faulted;
}
BOOL  m68k_eng_wake_waiters(struct M68KEmuContext *) { return FALSE; }
#endif
void  m68k_planar_touch(struct M68KEmuContext *, ULONG, ULONG) {}
#ifndef M68KEMU_HOST_CUSTOM_WBSTARTUP
void  m68k_wbstartup_queue(struct M68KEmuContext *) {}
void  m68k_watchdog_start(struct M68KEmuContext *) {}
void  m68k_watchdog_stop(struct M68KEmuContext *) {}
#endif
void  m68k_sync_windowptr(struct M68KEmuContext *) {}
void  m68k_dump_callring(struct M68KEmuContext *) {}
BOOL  m68k_engine_map(struct M68KEmuContext *) { return TRUE; }
void  m68k_engine_report(struct M68KEmuContext *) {}
unsigned m68kemu_host_engine_say_calls = 0;
unsigned m68kemu_host_engine_note_calls = 0;
void  m68k_engine_say(struct M68KEmuContext *, const char *, ...)
{
    ++m68kemu_host_engine_say_calls;
}
void  m68k_engine_note(struct M68KEmuContext *, const char *, ...)
{
    ++m68kemu_host_engine_note_calls;
}
const char *m68k_engine_name(struct M68KEmuContext *) { return "host test"; }
}
#endif
