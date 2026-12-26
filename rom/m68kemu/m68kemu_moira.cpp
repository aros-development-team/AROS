/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)
    m68kemu.library — Moira CPU subclass
*/
#include <aros/debug.h>
#include <exec/tasks.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"
#include "Moira/Moira.h"
#include <new>
#include <stdio.h>
#include <string.h>

using namespace moira;

struct M68KEngineCPURef
{
    struct M68KEngCPU *cpu;
    M68KEngineCPURef *next;
};

#define SENTINEL_ADDR 0xFFDEAD00u /* return address of the program itself, outside memory */
#define NEST_SENTINEL 0xFFDEAE00u /* return address of a call from native code, outside memory */
#define SV_TRAMP_ADDR 0x000108u   /* supervisor trampoline: skip frame + JMP (A5) */

#define ENG_SLICE     1024        /* instructions an engine run may retire before the loop looks around */
#define ENG_LOW       0x1000u     /* below: vectors and the host's stubs, the interpreter's */

/* generated calls whose result points into a buffer or string the program
   passed: the result is that address in the program's memory */
static bool returns_arg_pointer(const char *lib, ULONG lvo)
{
    static const struct { const char *lib; UWORD lvo; } t[] = {
        { "dos.library", 336 },        /* FGets */
        { "dos.library", 870 },        /* FilePart */
        { "dos.library", 876 },        /* PathPart */
        { "iffparse.library", 270 },   /* IDtoStr */
        { "intuition.library", 534 },  /* NextPubScreen */
        { "icon.library", 108 },       /* BumpRevision */
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (t[i].lvo == lvo && !strcmp(t[i].lib, lib))
            return true;
    return false;
}

static IPTR thunk_input_PutMsg(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_input_putmsg(ctx, M68KEmu_GetA(cpu, 0), M68KEmu_GetA(cpu, 1));
}

/* The input task holds the program lock, but has no program task state. */
static const struct M68KThunkEntry *input_thunk_entry(const struct M68KFakeLibBase *lib,
                                                      ULONG lvo, BOOL is_signal)
{
    if (!strcmp(lib->name, "exec.library"))
    {
        switch (lvo)
        {
        case 198: /* AllocMem uses the shared program heap. */
        case 210: /* FreeMem can free ordinary program memory under the lock. */
        case 324: /* Signal wakes a registered program task. */
        case 684: /* AllocVec uses the same program heap. */
        case 690: /* FreeVec has the same restriction as FreeMem. */
            break;
        case 366: /* PutMsg only queues to a program port and signals its task. */
        {
            static const struct M68KThunkEntry putmsg = { 366, thunk_input_PutMsg };
            return &putmsg;
        }
        default:
            return NULL;
        }
    }
    /* console.device -48 is RawKeyConvert, using only the event and keymap. */
    else if (lvo != 48 || strcmp(lib->name, "console.device"))
        return NULL;

    for (ULONG i = 0; i < lib->num_thunks; i++)
        if (lib->thunks[i].lvo == lvo && lib->thunks[i].thunk)
            return &lib->thunks[i];
    for (ULONG i = 0; is_signal && i < lib->num_gen_thunks; i++)
        if (lib->gen_thunks[i].lvo == lvo && lib->gen_thunks[i].thunk)
            return &lib->gen_thunks[i];
    return NULL;
}

/* The regular free thunks can reply to an IntuiMessage at a shadow address. */
static bool input_free_address(const struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size)
        return false;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return false;
    return true;
}

class AROSMoira : public Moira
{
    /* What a Line-F FPU step left for engFallback(). The delegate cannot
       leave Moira early: nothing registers the library's unwind tables on
       AROS, so no C++ exception may cross it. Moira enters the Line-F
       exception as usual and engFallback() takes that entry back. An RTE
       of a format 3 frame, which the core takes as a format error, is
       taken back the same way and completed by the host. */
    enum class LineFStep { NONE, COMPLETED, FAILED, EXCEPTION, RTE_FORMAT3 };
    struct
    {
        LineFStep outcome;
        u32 next_pc, pc0, vector_at, vector, frame_at, rte_sp;
        u32 fp_vector, fp_format, fp_pc, fp_ea;   /* EXCEPTION: what the step took */
        u16 sr, ird, irc;
        int exception;
        bool trace_exc, frame_kept;
        bool in_fallback;           /* inside engFallback()'s execute() */
        u8 frame[8];
    } linef = {};

    u32 trap_frame_top = 0;
    bool trap_frame_blocked = false;

    u32 mmu_registers[8] = {};
    struct
    {
        bool active = false;
        u16 extension = 0;
        u32 usp = 0;
    } mmu_movec;

    struct
    {
        bool active = false;
        u32 dividend = 0;
    } div_word;

    void cpuDidReset() override
    {
        for (int i = 0; i < 8; i++)
            mmu_registers[i] = 0;
    }

    static int mmuMovecIndex(u16 extension)
    {
        const int selector = extension & 0x0FFF;
        if (selector >= 0x003 && selector <= 0x007)
            return selector - 0x003;
        if (selector >= 0x805 && selector <= 0x807)
            return selector - 0x805 + 5;
        return -1;
    }

    void cancelMmuMovec()
    {
        if (!mmu_movec.active)
            return;
        setUSP(mmu_movec.usp);
        setIRC(mmu_movec.extension);
        mmu_movec.active = false;
    }

    void executeMmuMovec(u16 op, int index)
    {
        /* 68040 register fields with the TC and TTR enable bits excluded. */
        static constexpr u32 masks[] = {
            0x00004000,                         /* TC */
            0xFFFF6364, 0xFFFF6364, 0xFFFF6364, 0xFFFF6364, /* ITT0/1, DTT0/1 */
            0xFFFFFFF7,                         /* MMUSR */
            0xFFFFFE00, 0xFFFFFE00              /* URP, SRP */
        };
        const u32 next = getPC() + 4;

        /* Leave the general register nibble intact and borrow the inactive USP.
           Exception and IRQ entry cancel the swap before touching the frame or queue. */
        mmu_movec.active = true;
        mmu_movec.extension = getIRC();
        mmu_movec.usp = getUSP();
        setIRC((mmu_movec.extension & 0xF000) | 0x0800);
        if (op == 0x4E7A)
            setUSP(mmu_registers[index]);
        execute();
        if (!mmu_movec.active)
            return;
        if (getPC0() != next)
        {
            cancelMmuMovec(); /* STOP or HALT can leave the queue unconsumed. */
            return;
        }
        if (op == 0x4E7B)
            mmu_registers[index] = getUSP() & masks[index];
        setUSP(mmu_movec.usp);
        mmu_movec.active = false;
    }

public:
    struct M68KEmuContext *ctx;
    struct M68KTaskState *ts;       /* the task this CPU runs for */
    bool nested = false, nested_done = false, nested_returned = false;
    mutable const char *input_failure = nullptr;
    bool input_failure_logged = false;
    bool linea_borrowed = false;
    int  linea_nzvc = -1;
    u32  linea_target = M68KEMU_RTE_ADDR;
    u32  linea_saved_at = 0;
    u32  linea_saved_val = 0;

    explicit AROSMoira(struct M68KEmuContext *c, bool input_callback = false)
        : ctx(c), ts(input_callback ? nullptr : m68k_ts(c)) {}

    /* Borrow the Line-A vector slot that the core is about to read through
       the masked VBR, saving whatever sits there so didJumpToVector() can put
       it back at the exact address it was borrowed from. Uses raw memory
       access so a VBR below 0x400 works under low_guard without changing
       program writes. A slot on the library's stubs at 0x100-0x1BF is not
       borrowed: the core would fetch the borrowed bytes as code before they
       are put back. A slot inside the supervisor stack is not supported
       either, as the frame the core pushes lands on it. */
    void borrowLineAVector(u32 target)
    {
        restoreLineAVector();
        u32 slot = vectorSlot(10);
        if (ctx->mem_size < 4 || slot > ctx->mem_size - 4)
            return;
        if (slot < 0x1C0 && slot + 4 > 0x100)
            return;
        u32 cur = m68k_read32(ctx, slot);
        if (cur == target)
            return;
        /* For an unclaimed word, only the empty slot and the startup RTE
           need the fault stub. Let Moira fetch a program's own handler. */
        if (target == M68KEMU_FAULT_STUB && cur && cur != M68KEMU_RTE_ADDR)
            return;
        linea_saved_at = slot;
        linea_saved_val = cur;
        linea_borrowed = true;
        m68k_write32_raw(ctx, slot, target);
    }

    void restoreLineAVector()
    {
        if (!linea_borrowed)
            return;
        m68k_write32_raw(ctx, linea_saved_at, linea_saved_val);
        linea_borrowed = false;
    }

    void failInput(const char *reason) const
    {
        if (!input_failure)
            input_failure = reason;
    }

    void startNested(ULONG entry, ULONG sp, const ULONG regs[15], u16 sr = 0x2000)
    {
        reset();
        restoreLineAVector();
        setSR(sr);
        nested_done = false;
        nested_returned = false;
        input_failure = nullptr;
        eng_hold = false;
        eng_cb_pending = false;
        eng_cb_outer = nullptr;
        for (int i = 0; i < 8; i++)
            setD(i, regs[i]);
        for (int i = 0; i < 7; i++)
            setA(i, regs[8 + i]);
        sp -= 4;
        m68k_write32(ctx, sp, NEST_SENTINEL);
        setA(7, sp);
        setPC0(entry);
        setPC(entry);
        setIRD(m68k_read16(ctx, entry));
        setIRC(m68k_read16(ctx, entry + 2));
        nested = true;
    }

    void setThunkResult(u32 d0)
    {
        setD(0, d0);
        if (ts && ts->ccr_valid)
        {
            linea_nzvc = ts->ccr_val & 0x0F;
            ts->ccr_valid = FALSE;
        }
        else
            linea_nzvc = (d0 == 0) ? 4 : ((d0 & 0x80000000u) ? 8 : 0); /* TST.L D0 */
    }

    void inputThunk(const struct M68KFakeLibBase &lib, ULONG lvo)
    {
        const bool is_exec = lib.m68k_addr == ctx->m68k_sysbase;
        const bool is_signal = is_exec && lvo == 324;
        const struct M68KThunkEntry *found = input_thunk_entry(&lib, lvo, is_signal);
        if (!is_exec && !strcmp(lib.name, "exec.library"))
            found = nullptr;
        if (found && is_signal)
        {
            struct Task *target = static_cast<struct Task *>(m68k_to_host_or_shadow(ctx, getA(1)));
            if (!target || !m68k_ts_find(ctx, target))
                found = nullptr;
        }
        if (!found)
        {
            failInput((is_signal) ? "Signal could not be delivered" : "unsupported library call");
            return;
        }

        if (is_exec && (lvo == 210 || lvo == 690) && !input_free_address(ctx, getA(1)))
        {
            failInput("FreeMem/FreeVec requires ordinary program memory");
            return;
        }

        const bool is_putmsg = found->thunk == thunk_input_PutMsg;
        ULONG sp = getA(7);
        ULONG ret = m68k_read32(ctx, sp);
        setA(7, sp + 4);
        ULONG result = static_cast<ULONG>(found->thunk(ctx, this));
        if (is_putmsg && !result)
        {
            failInput("PutMsg could not be delivered");
            return;
        }
        setThunkResult(static_cast<u32>((is_putmsg) ? 0 : result));
        setPC0(ret);
        setPC(ret + 2);
    }

    /* ── The optional engine (m68kemu_engine.c) ─────────────────────── */

    /*
     * With M68KEMU_CPU=jit or auto every CPU still is this object: it keeps
     * the registers the thunks use, takes every exception and interrupt and
     * makes every library call. The engine gets the registers for a slice
     * of plain 68k code and gives them back; whatever instruction it stops
     * at without executing it (an A-line call, one it declines, one that
     * raises an exception, one it cannot fetch) is one execute() here.
     */
    M68KEngineCPURef *eng_cpu = nullptr; /* the engine's CPU for these registers */
    bool eng_none = false;          /* create failed: only a required FPU step retries */
    bool eng_hold = false;          /* the instruction at PC is the interpreter's */
    bool eng_cb_pending = false;    /* callback FPU state has not been seeded yet */
    const AROSMoira *eng_cb_outer = nullptr; /* suspended caller on this task's stack while in call68k() */

    ~AROSMoira() override { restoreLineAVector(); engDrop(); }
    AROSMoira(const AROSMoira &) = delete;          /* the engine CPU has one owner */
    AROSMoira &operator=(const AROSMoira &) = delete;

    /* by the task that holds the program's lock, as every engine call */
    void engDrop()
    {
        if (!eng_cpu)
            return;
        if (ctx->eng_active)
        {
            eng_cpu->next = ctx->eng_retired;
            ctx->eng_retired = eng_cpu;
        }
        else
        {
            ctx->eng_ops->cpu_destroy(eng_cpu->cpu);
            FreeVec(eng_cpu);
        }
        eng_cpu = nullptr;
    }

    bool engAttach(bool reset = false)
    {
        if (reset && eng_cpu)
            engDrop();
        if (eng_cpu)
            return true;
        if (eng_none || !ctx->eng_domain)
            return false;
        eng_cpu = static_cast<M68KEngineCPURef *>(AllocVec(sizeof(*eng_cpu), MEMF_ANY | MEMF_CLEAR));
        if (!eng_cpu || ctx->eng_ops->cpu_create(ctx->eng_domain, static_cast<APTR>(this),
                                               &eng_cpu->cpu) != M68KENG_OK || !eng_cpu->cpu)
        {
            FreeVec(eng_cpu);
            eng_cpu = nullptr;
            eng_none = true;
            return false;
        }
        return true;
    }

    /* the PC as an instruction boundary has it: both prefetch words read
       the way the core reads them, so that a return to one of the sentinel
       addresses ends the run as it does in the interpreter */
    void engSetPC(u32 pc)
    {
        setPC0(pc);
        setPC(pc);
        setIRD(read16(pc));
        setIRC(read16(pc + 2));
    }

    void engFault(const char *what, u32 pc, u32 opcode, const char *text)
    {
        eng_cb_pending = false;
        eng_cb_outer = nullptr;
        m68k_engine_say(ctx, "%s: the engine %s at PC %08lx (opcode %04lx%s%s), program stopped",
            m68k_engine_name(ctx), what,
            (unsigned long)pc, (unsigned long)opcode, text[0] ? ": " : "", text);
        ctx->eng_fault = TRUE;
        m68k_program_stop(ctx, TRUE);
    }

    bool engFPU() const
    {
        const struct M68KEngOps *ops = ctx->eng_ops;
        return ctx->eng_run && ctx->eng_host.fpu_profile == M68KENG_FPU_PROFILE_68040 &&
            ops && ops->abi_minor >= M68KENG_ABI_MINOR_FPU &&
            ops->size_of >= M68KENG_V11_SIZE_FPU_STEP_OPS &&
            (ops->caps & M68KENG_CAP_FPU) && ops->fpu_profile == ctx->eng_host.fpu_profile &&
            ops->fpu_get_state && ops->fpu_set_state && ops->fpu_step;
    }

    /* Interface 1.2 delivery of the enabled arithmetic exceptions, vectors
       49 to 54: the engine offers it and the domain was made with it */
    bool engFPUExc() const
    {
        const struct M68KEngOps *ops = ctx->eng_ops;
        return engFPU() && ops->abi_minor >= M68KENG_ABI_MINOR_FPU_EXC && (ops->caps & M68KENG_CAP_FPU_EXC) &&
            (ctx->eng_caps & M68KENG_CAP_FPU_EXC);
    }

    /* An arithmetic exception as the interface reports it: vectors 49 to
       54 with a format 0 frame (held from an earlier instruction) or a
       format 3 frame (a move out), at an even PC */
    bool engFPUArithmetic(ULONG vector, ULONG format, ULONG pc) const
    {
        return engFPUExc() && vector >= 49 && vector <= 54 && (format == 0 || format == 3) && !(pc & 1);
    }

    /* Enter the program's handler with supervisor SR and trace cleared.
       The existing exception hook and handler lookup use vectorSlot().
       The frame's extra long word is the instruction address for format 2
       or the effective address for format 3. */
    void engDeliverFPU(u16 sr, ULONG vector, ULONG format, ULONG stacked_pc, ULONG extra, ULONG fault_pc,
                       u16 opcode, M68kException kind)
    {
        setPC0(fault_pc);
        prepareException(kind, static_cast<u16>(vector), format, true);
        if (trap_frame_blocked)
        {
            trap_frame_blocked = false;
            return;
        }
        if ((sr & 0xE000) != 0x2000)
            setSR(static_cast<u16>((sr & ~0xC000) | 0x2000));
        flags &= ~State::TRACE_EXC;
        const u32 size = trapFrameSize(format);
        u32 sp = getA(7) - size;
        write16(sp, sr);
        write16(sp + 2, static_cast<u16>(stacked_pc >> 16));
        write16(sp + 4, static_cast<u16>(stacked_pc));
        write16(sp + 6, static_cast<u16>(format << 12 | vector * 4));
        if (size == 12)
        {
            write16(sp + 8, static_cast<u16>(extra >> 16));
            write16(sp + 10, static_cast<u16>(extra));
        }
        setA(7, sp);
        engEnterHandler(vector, fault_pc, opcode);
    }

    /* Mark an engine call (ops->run or ops->fpu_step) active on this task.
       A host MMIO write inside it may release the GIL to wait for audio I/O;
       while active, other tasks stay off the engine and wait on eng_waiters
       before entering it or starting a Forbid()/Disable() scope. */
    void engEnter()
    {
        ctx->eng_active = TRUE;
        ctx->eng_caller = FindTask(NULL);
    }

    /* Leave an engine call unconditionally, even on error or fault:
       clear active/caller, drain retired CPUs, flush deferred invalidation,
       then wake the engine waiters and any deferred chipset waiters. */
    void engLeave()
    {
        const struct M68KEngOps *ops = ctx->eng_ops;

        ctx->eng_active = FALSE;
        ctx->eng_caller = NULL;
        while (ctx->eng_retired)
        {
            M68KEngineCPURef *retired_cpu = ctx->eng_retired;
            ctx->eng_retired = retired_cpu->next;
            ops->cpu_destroy(retired_cpu->cpu);
            FreeVec(retired_cpu);
        }
        if (ctx->eng_invalidate_pending)
        {
            ctx->eng_invalidate_pending = FALSE;
            m68k_engine_invalidate(ctx);
        }
        if (m68k_eng_wake_waiters(ctx))
            ctx->eng_yield_needed = TRUE;
        if (ctx->eng_irq_deferred)
        {
            ctx->eng_irq_deferred = FALSE;
            m68k_chipset_wake_waiters(ctx);
        }
    }

    bool engCanRun() const
    {
        return !ctx->faulted && ts && !taskRemoved() &&
            ((ctx->emu_task && ts->task == ctx->emu_task) ? ctx->running : ts->running);
    }

    bool taskRemoved() const
    {
        if (ts == &ctx->orphan)
            return m68k_task_removed(ctx);
        return ts && ts->exec_task && !ts->running;
    }

    /* Wait until no other task is inside ops->run() or ops->fpu_step().
       The task inside the engine call takes the lock back before it leaves
       and wakes eng_waiters, so this wait gives up the lock even inside an
       interrupt handler or under guest-raised IPL, as in paula_wait_idle().
       True when the engine is idle and this CPU may proceed; false when the
       program faulted or stopped while waiting (do not attach or fault again),
       or on self-reentry / missing lock. */
    bool engWaitIdle(const char *what, u16 opcode)
    {
        if (ctx->faulted || taskRemoved())
            return false;
        if (ctx->eng_active)
        {
            if (!m68k_eng_wait_idle(ctx))
            {
                if (!ctx->faulted && engCanRun())
                    engFault(what, getPC0(), opcode, "");
                return false;
            }
            if (!engCanRun())
                return false;
        }
        return true;
    }

    bool engAttachFPU(bool reset = false)
    {
        if (!engWaitIdle("could not attach the FPU CPU", getIRD()))
            return false;
        if (__atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == FindTask(NULL))
        {
            eng_none = false;
            if (engAttach(reset))
                return true;
        }
        engFault("could not attach the FPU CPU", getPC0(), getIRD(), "");
        return false;
    }

    void engBeginCallbackFPU(const AROSMoira *outer)
    {
        eng_cb_pending = engFPU();
        eng_cb_outer = (eng_cb_pending && outer && outer->ctx == ctx && outer->ts == ts) ? outer : nullptr;
    }

    void engEndCallbackFPU()
    {
        eng_cb_pending = false;
        eng_cb_outer = nullptr;
    }

    /* Lazily attach and seed a callback's engine CPU on its first engine slice
       or Line-F FPU step. Follows eng_cb_outer past any intermediate callback
       that ran integer-only, so a nested callback sees its direct caller's
       FP registers. A caller without an engine CPU has reset state. */
    bool engEnsureCallbackFPU(bool required)
    {
        if (!eng_cb_pending)
            return true;
        if (!engFPU())
        {
            engEndCallbackFPU();
            return true;
        }
        const AROSMoira *src = eng_cb_outer;
        while (src && src->eng_cb_pending)
            src = src->eng_cb_outer;
        /* A caller that has no engine CPU never ran an FPU instruction:
           its FPU is in the reset state, which only a new engine CPU has.
           A callback with no caller on this task starts from a cleared
           state, as before. */
        bool reset = src && !src->eng_cpu;

        /* engSlice already checked for idle. A Line-F step waits for idle
           before replacing a reused CPU, so engDrop destroys it at once. */
        if (!(required ? engAttachFPU(reset) : engAttach(reset)))
            return false;
        if (reset)
        {
            engEndCallbackFPU();
            return true;
        }

        const struct M68KEngOps *ops = ctx->eng_ops;
        struct M68KEngFPUState state = {};
        state.size_of = sizeof(state);
        state.version = M68KENG_FPU_STATE_V1;
        if (src && ops->fpu_get_state(src->eng_cpu->cpu, &state) != M68KENG_OK)
        {
            engFault("could not read the caller's FPU state", getPC0(), getIRD(), "");
            return false;
        }
        /* Copy the architectural bank and controls only. Any pending
           exception and its internal frame belong to the suspended CPU. */
        state.internal_size = 0;
        state.internal_version = M68KENG_FPU_INTERNAL_V1;
        if (ops->fpu_set_state(eng_cpu->cpu, &state) != M68KENG_OK)
        {
            engFault("could not initialize the callback FPU", getPC0(), getIRD(), "");
            return false;
        }
        engEndCallbackFPU();
        return true;
    }

    /* The engine's step of the FPU instruction Moira selected: NONE when
       it declines (Moira takes the Line-F exception), FAILED after
       engFault() (the instruction is not run), COMPLETED with next_pc,
       EXCEPTION for an arithmetic exception the step took (format 3: the
       instruction completed and its registers are kept). */
    LineFStep engStepLineF(u16 opcode)
    {
        if (eng_cb_pending ? !engEnsureCallbackFPU(true) : !engAttachFPU())
            return LineFStep::FAILED;
        if (!m68k_engine_map(ctx))
        {
            engFault("could not map memory for the FPU", getPC0(), opcode, "");
            return LineFStep::FAILED;
        }

        struct M68KEngFPUStep step = {};
        step.size_of = sizeof(step);
        step.pc = getPC0();
        step.sr = getSR();
        step.opcode = opcode;
        step.extension = getIRC();
        for (int i = 0; i < 8; i++)
        {
            step.d[i] = getD(i);
            step.a[i] = getA(i);
        }
        engEnter();
        LONG result = ctx->eng_ops->fpu_step(eng_cpu->cpu, &step);
        engLeave();
        if (ctx->faulted || taskRemoved())
            return LineFStep::FAILED;
        if (result == M68KENG_ERR_UNSUPPORTED)
            return LineFStep::NONE;
        if (result == M68KENG_OK && step.vector)
        {
            if (!engFPUArithmetic(step.vector, step.format, step.stacked_pc))
            {
                engFault("took an FPU exception the host does not deliver", getPC0(), opcode, "");
                return LineFStep::FAILED;
            }
            linef.fp_vector = step.vector;
            linef.fp_format = step.format;
            linef.fp_pc = step.stacked_pc;
            linef.fp_ea = step.ea;
            if (step.format == 3)
                for (int i = 0; i < 8; i++)
                {
                    setD(i, step.d[i]);
                    setA(i, step.a[i]);
                }
            return LineFStep::EXCEPTION;
        }
        if (result != M68KENG_OK || (step.next_pc & 1))
        {
            engFault("failed to retire the FPU instruction", getPC0(), opcode, "");
            return LineFStep::FAILED;
        }
        for (int i = 0; i < 8; i++)
        {
            setD(i, step.d[i]);
            setA(i, step.a[i]);
        }
        linef.next_pc = step.next_pc;
        return LineFStep::COMPLETED;
    }

    /* Match Moira::jumpToVector(): 68000 ignores VBR, later models mask bit 0. */
    u32 vectorSlot(ULONG vector) const
    {
        u32 vbr = cpuModel == Model::M68000 ? 0 : (getVBR() & ~1u);
        return vbr + static_cast<u32>(vector) * 4;
    }

    /* The library's own write of a stub into a vector slot. The low memory
       guard is for the program's writes: a program's table below 0x400 gets
       the stub too. The cells at 0-7 and the stubs at 0x100-0x1BF are never
       written; that refusal is reported like the guard's. */
    void pokeVectorSlot(u32 slot, u32 value)
    {
        if (slot < 8 || (slot < 0x1C0 && slot + 4 > 0x100))
            m68k_low_write_trap(ctx, slot, "exception hook");
        else
            m68k_write32_raw(ctx, slot, value);
    }

    /* Called from willExecute() before Moira's Line-F entry, for a step
       that completed or failed, or before its format error entry for an
       RTE of a format 3 frame. Keep what engFallback() needs to take the
       entry back, and point the vector (11, or 14) at the host's RTE for
       its duration: the program's vector may be zero or odd, and an odd one
       would send Moira into its address error path. */
    bool engKeepLineF(LineFStep outcome, unsigned vector = 11)
    {
        u32 slot = vectorSlot(vector);
        u32 saved = m68k_read32(ctx, slot);
        if (saved != M68KEMU_RTE_ADDR)
        {
            pokeVectorSlot(slot, M68KEMU_RTE_ADDR);
            /* The helper can refuse a protected or out-of-range slot. */
            if (m68k_read32(ctx, slot) != M68KEMU_RTE_ADDR)
                return false;
        }
        linef.outcome = outcome;
        linef.sr = getSR();
        linef.trace_exc = (flags & State::TRACE_EXC) != 0;
        linef.exception = exception;
        linef.pc0 = getPC0();
        linef.ird = getIRD();
        linef.irc = getIRC();
        /* Moira's frame goes to the supervisor stack it is about to use */
        linef.frame_at = (getSR() & 0x2000) ? getA(7) - 8 : ((getSR() & 0x1000) ? getMSP() : getISP()) - 8;
        linef.frame_kept = m68k_in_mem(ctx, linef.frame_at, 8);
        if (linef.frame_kept)
            memcpy(linef.frame, ctx->mem + linef.frame_at, 8);
        linef.rte_sp = getA(7);
        linef.vector_at = slot;
        linef.vector = saved;
        return true;
    }

    /* One word division of the core. The pinned core is built with its
       Musashi helpers, which set Z for a non-zero quotient, leave C as it
       was on overflow, and return zero for the most negative dividend over
       -1. Put the result right once the instruction has completed: C
       clear, that one quotient an overflow with the register as it was,
       and Z and N from the quotient unless it overflowed. An exception or
       interrupt entered instead, the zero divide included, clears the mark
       and everything stays the core's. A stopped or halted core runs
       nothing and is left alone as well. */
    void executeDivWord(u16 op)
    {
        const int dn = (op >> 9) & 7;

        div_word.active = true;
        div_word.dividend = getD(dn);
        execute();
        if (!div_word.active)
            return;
        div_word.active = false;
        if (flags & (State::STOPPED | State::HALTED))
            return;

        reg.sr.c = false;
        if ((op & 0x0100) && div_word.dividend == 0x80000000 && getD(dn) == 0)
        {
            setD(dn, div_word.dividend);
            reg.sr.v = true;
        }
        if (!reg.sr.v)
        {
            const u16 quotient = (u16)getD(dn);

            reg.sr.z = quotient == 0;
            reg.sr.n = (quotient & 0x8000) != 0;
        }
    }

    /* One instruction of the core. The 68040 PFLUSH and PTEST are not given
       to it as they are: its handlers for them only throw. There is no MMU
       here, so the translation cache is empty and translation is off: in
       supervisor mode both do nothing, and the core runs a NOP in their
       place, with its own prefetch, trace and interrupt handling. In user
       mode they are privileged, and the core takes its privilege violation
       on a RESET in their place. An exception or interrupt taken instead
       refills the prefetch from memory, so the instruction is seen again. */
    void executeInsn()
    {
        const u16 op = getIRD();

        if ((op & 0xF0C0) == 0x80C0)
        {
            executeDivWord(op);
            return;
        }
        if (cpuModel == Model::M68LC040 && (op == 0x4E7A || op == 0x4E7B) && (getSR() & 0x2000))
        {
            const int index = mmuMovecIndex(getIRC());
            if (index >= 0)
            {
                executeMmuMovec(op, index);
                return;
            }
        }
        if (cpuModel == Model::M68LC040 && ((op & 0xFFE0) == 0xF500 || (op & 0xFFD8) == 0xF548))
            setIRD((getSR() & 0x2000) ? 0x4E71 : 0x4E70);
        execute();
    }

    /* One interpreter instruction. After a Line-F FPU step, Moira has
       entered the Line-F exception: SR to supervisor without trace, a
       format 0 frame of 8 bytes, a jump to M68KEMU_RTE_ADDR with its
       prefetch. Take all of it back, then continue at the step's next PC
       or, for a failed step, stay at the instruction. False when no
       instruction ran: a step that took an exception held from an earlier
       instruction (format 0) delivers it before its own instruction. */
    bool engFallback()
    {
        linef.in_fallback = true;
        executeInsn();
        linef.in_fallback = false;
        if (linef.outcome == LineFStep::NONE)
            return true;
        LineFStep outcome = linef.outcome;
        linef.outcome = LineFStep::NONE;

        setA(7, getA(7) + 8);
        if (linef.frame_kept)
            memcpy(ctx->mem + linef.frame_at, linef.frame, 8);
        if (linef.vector != M68KEMU_RTE_ADDR)
            pokeVectorSlot(linef.vector_at, linef.vector);
        /* In the usual supervisor case SR has not changed: setSR() would
           only set CHECK_IRQ and keep the next instructions slow. */
        if (getSR() != linef.sr)
            setSR(linef.sr);
        if (linef.trace_exc)
            flags |= State::TRACE_EXC;
        exception = linef.exception;

        if (outcome == LineFStep::FAILED)
        {
            setPC0(linef.pc0);
            setPC(linef.pc0);
            setIRD(linef.ird);
            setIRC(linef.irc);
            return true;
        }
        if (outcome == LineFStep::RTE_FORMAT3)
        {
            engReturnFormat3();
            return true;
        }
        if (outcome == LineFStep::EXCEPTION)
        {
            engDeliverFPU(linef.sr, linef.fp_vector, linef.fp_format, linef.fp_pc, linef.fp_ea, linef.pc0,
                          linef.ird, static_cast<M68kException>(linef.fp_vector));
            return linef.fp_format != 0;
        }

        /* LC040 full prefetch. Poll between the two reads, before the
           second bus callback. */
        u32 next = linef.next_pc;
        setPC(next);
        setIRC(lineFReadProgram(next, false));
        setPC0(next);
        setIRD(getIRC());
        setIRC(lineFReadProgram(next + 2, true));
        readBuffer = getIRC();

        if ((flags & (State::CHECK_BP | State::TRACE_EXC)) == State::CHECK_BP)
        {
            if (debugger.softstopMatches(getPC0())) didReachSoftstop(getPC0());
            if (debugger.breakpointMatches(getPC0())) didReachBreakpoint(getPC0());
        }
        return true;
    }

    /* An RTE whose frame is format 3, the 68040's floating-point
       post-instruction frame: the core knows formats 0, 1, 2 and 11 only.
       Only when the host asked for the delivery of the arithmetic FPU
       exceptions and got it, as it delivers such frames then (without it
       the format error stays, as before), and only for an instruction
       engFallback() runs, which takes the core's entry back. */
    bool engRTEFormat3()
    {
        u32 sp = getA(7);
        return linef.in_fallback && cpuModel == Model::M68LC040 && engFPUExc() && getIRD() == 0x4E73 &&
            (getSR() & 0x2000) &&
            m68k_in_mem(ctx, sp, 12) && (m68k_read16(ctx, sp + 6) >> 12) == 3;
    }

    /* The return the 68040 makes from a format 3 frame of 12 bytes: SR and
       PC from it, the effective address dropped. A frame with an odd PC
       stops the program: the host has no address error to give here. */
    void engReturnFormat3()
    {
        u32 sp = linef.rte_sp;
        u16 sr = m68k_read16(ctx, sp);
        u32 pc = m68k_read32(ctx, sp + 2);

        if (pc & 1)
        {
            engFault("returned through a format 3 frame to an odd PC", linef.pc0, linef.ird, "");
            setPC0(linef.pc0);
            setPC(linef.pc0);
            setIRD(linef.ird);
            setIRC(linef.irc);
            return;
        }
        setA(7, sp + 12);
        setSR(sr);
        engSetPC(pc);
    }

    u16 lineFReadProgram(u32 addr, bool poll)
    {
        if constexpr (MOIRA_EMULATE_FC)
            fcl = FC::USER_PROG;
        if ((flags & State::CHECK_WP) && debugger.watchpointMatches(addr, Word))
            didReachWatchpoint(addr);
        if (poll)
            reg.ipl = getIPL();
        return read16(addr);
    }

    /*
     * An exception of an FPU instruction in a run with the FPU profile. The
     * engine may have committed part of the instruction (FPSR, FPIAR), and
     * the interpreter must not run it again: through Line-F it would replay
     * that work and reach the guest as vector 11. The host enters the
     * guest's handler itself, as the 68040 does: a taken FTRAPcc with a
     * format 2 frame (the PC after the instruction and the instruction's
     * address), BSUN with a format 0 frame (the instruction, to retry).
     * With interface 1.2 delivery the enabled arithmetic exceptions,
     * vectors 49 to 54, come with their format: 3 for a move out (the PC
     * after it and the address written), 0 for one held from an earlier
     * instruction (this instruction, not run). Without delivery they stop
     * the program. False: the exit is not one of these, and the
     * interpreter takes the instruction as for any other exception.
     */
    bool engFPUException(const struct M68KEngExit &ex)
    {
        u16 op = (u16)ex.opcode;
        bool ftrap = ex.vector == 7 && (op & 0xFFF8) == 0xF278 && (op & 7) >= 2 && (op & 7) <= 4;

        if ((op & 0xFE00) != 0xF200 || !engFPU() || (ex.vector != 7 && (ex.vector < 48 || ex.vector > 54)))
            return false;
        /* the engine ran in its model: supervisor, no trace, A7 the
           interrupt stack, so the frame goes where A7 points */
        if (ftrap)
            engDeliverFPU(getSR(), 7, 2, ex.address, ex.pc, ex.pc, op, M68kException::TRAPV);
        else if (ex.vector == 48)
            engDeliverFPU(getSR(), 48, 0, ex.address, 0, ex.pc, op, static_cast<M68kException>(48));
        else if (engFPUArithmetic(ex.vector, ex.format, ex.address))
            engDeliverFPU(getSR(), ex.vector, ex.format, ex.address, ex.ea, ex.pc, op,
                          static_cast<M68kException>(ex.vector));
        else
            engFault("raised an FPU exception the host does not deliver", ex.pc, op, "");
        return true;
    }

    /*
     * Enter the handler for an exception the engine delivers. The zero
     * slot is resolved here because pokeVectorSlot() may refuse a
     * relocated slot that overlaps reserved low memory.
     * The stub gives eligible vectors a chance to enter tc_TrapCode before
     * the fault report. An odd vector handler address stops the program.
     */
    void engEnterHandler(ULONG vector, ULONG pc, u16 opcode)
    {
        u32 handler = m68k_read32(ctx, vectorSlot(vector));

        if (!handler)
            handler = M68KEMU_FAULT_STUB;
        if (handler & 1)
        {
            char text[48];

            snprintf(text, sizeof(text), "vector %lu holds the odd address %08lx",
                     (unsigned long)vector, (unsigned long)handler);
            engFault("raised an FPU exception whose handler is odd", pc, opcode, text);
            return;
        }
        engSetPC(handler);
        if (handler == M68KEMU_FAULT_STUB)
            dispatchTrapCode(static_cast<int>(vector));
    }

    /* The interpreter takes the next instruction: counted, so that a run on
       the engine says how much of it the engine did */
    bool engNo()
    {
        ctx->eng_interp++;
        return false;
    }

    /*
     * Run the program on the engine from here, when it can take over at
     * this point: true when it ran, with the instructions it retired; the
     * loop then looks at its conditions again. False: one execute() is due.
     *
     * The engine takes over only at a plain instruction boundary: nothing
     * pending in the core (stopped, trace, an interrupt to check), no
     * interrupt level asserted or raised and not yet taken (the engine
     * does not poll it), the status register inside the
     * engine's model (supervisor, no trace, interrupt stack), the PC in the
     * program's memory above the first page, and the program's lock held.
     */
    bool engSlice(bool irq_pending, ULONG &retired)
    {
        const struct M68KEngOps *ops = ctx->eng_ops;
        struct M68KEngExit ex;
        ULONG v = 0;
        u32 pc = getPC0();
        u16 sr = getSR();

        retired = 0;
        if (eng_hold)
        {
            eng_hold = false;
            return engNo();
        }
        if (ctx->eng_active || flags || getIPL() || irq_pending || pc < ENG_LOW || (pc & 1) || pc >= ctx->mem_size ||
            (sr & M68KENG_SR_MODEL_MASK) != M68KENG_SR_MODEL_VALUE)
            return engNo();
        /* one engine call at a time for the program: only the task that
           holds the program's lock makes one */
        if (__atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) != FindTask(NULL))
            return engNo();
        if (eng_cb_pending)
        {
            if (!engEnsureCallbackFPU(false))
            {
                if (ctx->faulted)
                    return true;
                return engNo();
            }
        }
        else if (!engAttach())
        {
            if (!ctx->eng_cpu_said)
            {
                ctx->eng_cpu_said = TRUE;
                m68k_engine_say(ctx, "%s: the engine has no CPU for one of its tasks or calls: the interpreter runs it",
                    m68k_engine_name(ctx));
            }
            return engNo();
        }
        if (!m68k_engine_map(ctx))
            return engNo();
        struct M68KEngCPU *ecpu = eng_cpu->cpu;

        for (int i = 0; i < 8; i++)
        {
            ops->set_reg(ecpu, M68KENG_REG_D0 + i, getD(i));
            ops->set_reg(ecpu, M68KENG_REG_A0 + i, getA(i));
        }
        if (ops->set_reg(ecpu, M68KENG_REG_SR, sr) != M68KENG_OK || ops->set_reg(ecpu, M68KENG_REG_PC, pc) != M68KENG_OK)
            return engNo();

        memset(&ex, 0, sizeof(ex));
        ex.size_of = sizeof(ex);
        /* A host MMIO write can drop the GIL to wait for audio I/O. Other
           tasks use the interpreter or wait on eng_waiters until this engine
           call returns. */
        engEnter();
        LONG status = ops->run(ecpu, ENG_SLICE, &ex);
        engLeave();
        if (ctx->faulted || taskRemoved())
            return true;
        if (status != M68KENG_OK)
        {
            /* nothing ran and nothing changed; the host did something the
               interface does not allow */
            engFault("refused to run", pc, m68k_read16(ctx, pc), "");
            return true;                    /* the program is stopped: nothing more of it runs */
        }

        /* the status register first: it decides which stack pointer A7 is */
        ops->get_reg(ecpu, M68KENG_REG_SR, &v);
        if ((v ^ sr) & 0xFF00)
            setSR((u16)v);
        else
            setCCR((u8)v);
        for (int i = 0; i < 8; i++)
        {
            ops->get_reg(ecpu, M68KENG_REG_D0 + i, &v);
            setD(i, (u32)v);
            ops->get_reg(ecpu, M68KENG_REG_A0 + i, &v);
            setA(i, (u32)v);
        }
        retired = ex.retired;
        if (ex.reason == M68KENG_STOP_HOST || ex.reason == M68KENG_STOP_FAULT)
        {
            /* the end of the program: its PC is not fetched from again */
            ex.text[M68KENG_TEXT_SIZE - 1] = 0;
            engFault(ex.reason == M68KENG_STOP_FAULT ? "failed" : "stopped on a host access", ex.pc,
                     m68k_read16(ctx, ex.pc), ex.text);
            return true;
        }
        if (ex.reason == M68KENG_STOP_EXCEPTION && engFPUException(ex))
            return true;
        ops->get_reg(ecpu, M68KENG_REG_PC, &v);
        engSetPC(static_cast<u32>(v));
        if (ex.reason != M68KENG_STOP_BUDGET || !ex.retired)
            eng_hold = true;                /* A-line, declined, exception, no fetch: Moira's */
        return true;
    }

    /* The CPU callbacks keep the RAM and device paths separate. The chipset
       can wait for Paula or the blitter and keeps state that only the
       program's own tasks change, so an input handler callback gets none of it. */
    u16 customRead16(u16 reg) const
    {
        if (!ts)
        {
            failInput("custom register read");
            return 0;
        }
        return m68k_chipset_read16(ctx, reg);
    }

    void customWrite16(u16 reg, u16 val) const
    {
        if (!ts)
        {
            failInput("custom register write");
            return;
        }
        m68k_chipset_write16(ctx, reg, val);
    }

    /*
     * Supervisor() redirect: push an exception frame for the caller's
     * return, then arrange for Moira's LINEA exception to land at the
     * user function via a trampoline that preserves supervisor mode.
     *
     * After willExecute returns, Moira will:
     *   1. Capture old SR (already done before willExecute)
     *   2. Enter supervisor mode
     *   3. Push exception frame (old_SR, PC-2) onto SSP
     *   4. Jump to LINEA vector
     *
     * We redirect the LINEA vector to SV_TRAMP_ADDR which skips
     * Moira's frame and JMPs to (A5) = userFunc, staying in
     * supervisor mode. The user function's RTE pops our manually
     * pushed frame, returning to the original caller.
     */
    void dispatchSupervisor(u32 ret_addr)
    {
        ULONG userFunc = ts->sv_redirect;
        ts->sv_redirect = 0;

        /* Push exception frame for the user function's RTE:
           68020 format: vector_offset(word) + PC(long) + SR(word) = 8 bytes
           68000 format: PC(long) + SR(word) = 6 bytes */
        /* The frame's SR is the caller's own: the program runs in supervisor
           mode here from reset, and an RTE into user mode would hand it the
           never-initialised user stack pointer. */
        u32 sp = getA(7);
        sp -= 2; m68k_write16(ctx, sp, 0x0000);  /* vector offset (68020) */
        sp -= 4; m68k_write32(ctx, sp, ret_addr); /* return PC */
        sp -= 2; m68k_write16(ctx, sp, getSR() & 0xFFFF); /* SR: the caller's */
        setA(7, sp);

        /* Redirect LINEA vector to supervisor trampoline (borrowed through the
           masked VBR by willExecute() once handleLineA() returns). */
        linea_target = SV_TRAMP_ADDR;

        /* Set PC so Moira's exception frame points to userFunc.
           68020 pushes reg.pc0, 68000 pushes reg.pc-2. */
        setPC0(userFunc);
        setPC(userFunc + 2);

        if (ctx->trace_calls) bug("[m68kemu] Supervisor: dispatching to 0x%lx, ret=0x%lx\n",
            (unsigned long)userFunc, (unsigned long)ret_addr);
    }

    /* CINV, CPUSH and MOVE16 at pc: carry it out and point the exception
       frame past it; false for any other F-line instruction */
    bool emulate040(u32 pc)
    {
        u16 op = getIRD();
        u32 len, src, dst, i;

        if ((op & 0xFF00) == 0xF400)                /* CINV, CPUSH */
        {
            len = 2;
            m68k_engine_invalidate(ctx);               /* an engine's translations are the cache there is */
        }
        else if ((op & 0xFFF8) == 0xF620)           /* MOVE16 (Ax)+,(Ay)+ */
        {
            u16 ext = m68k_read16(ctx, pc + 2);
            int ax = op & 7, ay = (ext >> 12) & 7;

            if ((ext & 0x8FFF) != 0x8000)
                return false;
            src = getA(ax) & ~15u;
            dst = getA(ay) & ~15u;
            for (i = 0; i < 16; i += 4)
                m68k_write32(ctx, dst + i, m68k_read32(ctx, src + i));
            setA(ax, getA(ax) + 16);
            if (ay != ax)
                setA(ay, getA(ay) + 16);
            len = 4;
        }
        else if ((op & 0xFFE0) == 0xF600)           /* MOVE16 with an absolute address */
        {
            int ay = op & 7, mode = (op >> 3) & 3;
            u32 abs = m68k_read32(ctx, pc + 2);

            if (mode == 0 || mode == 2) { src = getA(ay); dst = abs; }   /* (Ay)+/(Ay) -> abs */
            else                        { src = abs; dst = getA(ay); }   /* abs -> (Ay)+/(Ay) */
            src &= ~15u;
            dst &= ~15u;
            for (i = 0; i < 16; i += 4)
                m68k_write32(ctx, dst + i, m68k_read32(ctx, src + i));
            if (mode < 2)
                setA(ay, getA(ay) + 16);
            len = 6;
        }
        else
            return false;

        setPC0(pc + len);
        setPC(pc + len + 2);
        return true;
    }

    /* the core keeps all 16 low CACR bits on a 68040; the chip implements
       only DE (bit 31) and IE (bit 15), which is how programs tell an 040
       from an 020/030 */
    void didChangeCACR(u32 value) override
    {
        reg.cacr &= 0x80008000;
    }

    /* Byte accesses reach the CIAs as well as the custom chips. */
    bool inputBlocksChipset(u32 addr, bool write) const
    {
        if (ts || !m68k_chipset_mapped(addr))
            return false;
        if (addr >= M68KEMU_CIA_BASE && addr < M68KEMU_CIA_END)
            failInput(write ? "CIA register write" : "CIA register read");
        else
            failInput(write ? "custom register write" : "custom register read");
        return true;
    }

    u8 read8(u32 addr) const override
    {
        u8 value;
        if (inputBlocksChipset(addr, false))
            return 0;
        if (m68k_chipset_mapped(addr) && m68k_chipset_read8(ctx, addr, getPC0(), &value))
            return value;
        if (addr >= ctx->mem_size) return 0;
        return ctx->mem[addr];
    }

    u16 read16(u32 addr) const override
    {
        if (addr >= NEST_SENTINEL && addr < NEST_SENTINEL + 2)
        {
            if (nested)
            {
                auto *self = const_cast<AROSMoira*>(this);
                self->nested_done = self->nested_returned = true;
            }
            return M68K_OP_STOP;
        }
        if (addr >= SENTINEL_ADDR && addr < SENTINEL_ADDR + 2)
        {
            if (ts)
                const_cast<AROSMoira*>(this)->ctx->running = FALSE;
            else
                failInput("reached the program exit sentinel");
            return M68K_OP_STOP;
        }
        if ((addr & CUSTOM_MASK) == CUSTOM_BASE)
            return customRead16(addr & 0xFFE);
        if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return 0;
        return ((u16)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
    }

    bool inputBlocksPlaneWrite(u32 addr) const
    {
        /* Plane writes can call WriteChunkyPixels on a native screen. */
        if (ts || !ctx->plane_base || addr < ctx->plane_base ||
            addr - ctx->plane_base >= ctx->plane_size * ctx->plane_depth)
            return false;
        failInput("screen plane write");
        return true;
    }

    void write8(u32 addr, u8 val) const override
    {
        if (inputBlocksChipset(addr, true))
            return;
        if (m68k_chipset_mapped(addr) && m68k_chipset_write8(ctx, addr, val, getPC0()))
            return;
        if (addr >= ctx->mem_size) return;
        if (ctx->low_guard && (addr < 8 || (addr >= 0x100 && addr < 0x1C0)))
        {
            if (ts && ctx->low_trap_count++ < 8 && ctx->trace_calls)
                bug("[m68kemu] CPU wrote into the vector table at %08x from PC %08x (dropped)\n",
                    (unsigned)addr, (unsigned)getPC0());
            return;
        }
        if (inputBlocksPlaneWrite(addr)) return;
        ctx->mem[addr] = val;
        if (ctx->plane_base) m68k_planar_touch(ctx, addr, 1);
    }

    void write16(u32 addr, u16 val) const override
    {
        if (trap_frame_blocked)
            return;
        if ((addr & CUSTOM_MASK) == CUSTOM_BASE)
        {
            customWrite16(addr & 0xFFE, val);
            return;
        }
        if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return;
        if (ctx->low_guard && (addr < 8 || (addr >= 0x100 && addr < 0x1C0)))
        {
            if (ts && ctx->low_trap_count++ < 8 && ctx->trace_calls)
                bug("[m68kemu] CPU wrote into the vector table at %08x from PC %08x (dropped)\n",
                    (unsigned)addr, (unsigned)getPC0());
            return;
        }
        if (inputBlocksPlaneWrite(addr)) return;
        ctx->mem[addr]     = (u8)(val >> 8);
        ctx->mem[addr + 1] = (u8)(val);
        if (ctx->plane_base) m68k_planar_touch(ctx, addr, 2);
    }

    u16 read16OnReset(u32 addr) const override
    {
        if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return 0;
        return ((u16)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
    }

    u16 read16Dasm(u32 addr) const override
    {
        if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return 0;
        return ((u16)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
    }

    void willInterrupt(u8 level) override
    {
        cancelMmuMovec();
        div_word.active = false;
        ctx->last_exc = 24 + level;
        ctx->last_exc_pc = getPC0();
    }

    static bool isTrapCodeVector(int vector)
    {
        return (vector >= 2 && vector <= 9) || vector == 11 ||
               vector == 14 || (vector >= 32 && vector <= 54);
    }

    static u32 trapFrameSize(u32 format)
    {
        return (format == 2 || format == 3) ? 12 : 8;
    }

    /* The backing arena also spans the pages decoded by the chipset. */
    bool trapRAM(u32 addr, u32 size) const
    {
        if (!m68k_in_mem(ctx, addr, size))
            return false;
        u32 end = addr + size;
        return !(addr < M68KEMU_CIA_END && end > M68KEMU_CIA_BASE) &&
               !(addr < M68KEMU_CUSTOM_END && end > M68KEMU_CUSTOM_BASE);
    }

    ULONG installedTrapCode(ULONG shadow) const
    {
        if (!m68k_in_mem(ctx, shadow, M68K_TC_TRAPCODE + 4))
            return 0;
        const ULONG trap = m68k_read32(ctx, shadow + M68K_TC_TRAPCODE);
        return (trap == M68KEMU_FAULT_STUB) ? 0 : trap;
    }

    bool trapStackFits(u32 top, u32 frame_size, ULONG shadow, bool push_vector) const
    {
        /* Reserve the stub's Line-A frame and, for task entry, the vector. */
        const u32 extra = 8 + (push_vector ? 4 : 0);
        if ((top & 1) || top < extra || frame_size > top - extra)
            return false;
        u32 bottom = top - frame_size - extra;
        if (!trapRAM(bottom, top - bottom) ||
            m68k_guest_write_guarded(ctx, bottom, top - bottom))
            return false;

        if (!m68k_in_mem(ctx, shadow, M68K_TC_SPUPPER + 4))
            return true;
        ULONG lower = m68k_read32(ctx, shadow + M68K_TC_SPLOWER);
        ULONG upper = m68k_read32(ctx, shadow + M68K_TC_SPUPPER);
        return !lower || upper <= lower || top < lower || top > upper || bottom >= lower;
    }

    void reportFault()
    {
        if (taskRemoved())
            return;

        m68k_log(ctx, "%s: unhandled exception %lu at PC %08lx, program stopped%s",
                 ctx->program_name[0] ? ctx->program_name : "68k program",
                 static_cast<unsigned long>(ctx->last_exc), static_cast<unsigned long>(ctx->last_exc_pc),
                 ctx->trace_calls ? "" : " (SetEnv M68KEMU_TRACE 1 for registers and the last instructions)");
        if (ctx->trace_calls)
        {
            bug("[m68kemu]   D0 %08x D1 %08x D2 %08x A0 %08x A1 %08x A2 %08x A5 %08x A6 %08x SP %08x\n",
                static_cast<unsigned>(getD(0)), static_cast<unsigned>(getD(1)), static_cast<unsigned>(getD(2)),
                static_cast<unsigned>(getA(0)), static_cast<unsigned>(getA(1)), static_cast<unsigned>(getA(2)),
                static_cast<unsigned>(getA(5)), static_cast<unsigned>(getA(6)), static_cast<unsigned>(getA(7)));
            bug("[m68kemu]   last instructions:\n");
            /* If the PC ran through low memory, show what led into it. */
            ULONG end = 512;
            while (end > 1 && ctx->pc_ring[(ctx->pc_ring_pos + end - 1) & 511] < 0x400)
                end--;
            if (end < 512)
                bug("[m68kemu]   (then %lu instructions in low memory)\n", static_cast<unsigned long>(512 - end));
            const ULONG start = end > 40 ? end - 40 : 0;
            for (ULONG j = start; j < end; j++)
            {
                [[maybe_unused]] const ULONG pc = ctx->pc_ring[(ctx->pc_ring_pos + j) & 511];
                bug("[m68kemu]   %08x: %04x %04x %04x\n", static_cast<unsigned>(pc),
                    static_cast<unsigned>(m68k_read16(ctx, pc)), static_cast<unsigned>(m68k_read16(ctx, pc + 2)),
                    static_cast<unsigned>(m68k_read16(ctx, pc + 4)));
            }
        }
        m68k_program_stop(ctx, TRUE);
    }

    void trapStackFault(unsigned vector)
    {
        m68k_log(ctx, "%s: tc_TrapCode skipped on vector %u (unsafe exception stack)",
                 ctx->program_name[0] ? ctx->program_name : "68k program", vector);
        reportFault();
    }

    void prepareTrapFrame(u16 vector, u32 format, bool engine)
    {
        if (!isTrapCodeVector(vector))
            return;

        /* Supervisor entry keeps M, so select its stack even from user mode. */
        trap_frame_top = (getSR() & 0x1000) ? getMSP() : getISP();
        u32 handler = m68k_read32(ctx, vectorSlot(vector));
        if (handler != M68KEMU_FAULT_STUB && !(engine && handler == 0))
            return;

        const ULONG shadow = m68k_task_shadow(ctx, ts->task);
        const bool push_vector =
            vector != static_cast<u16>(M68kException::LINEF) || installedTrapCode(shadow);
        if (!trapStackFits(trap_frame_top, trapFrameSize(format), shadow, push_vector))
        {
            /* The core still completes the entry. Drop its frame writes and
               report directly, so the fault stub needs no second frame. */
            trap_frame_blocked = true;
            trapStackFault(vector);
        }
    }

    void didExecute(M68kException exc, u16) override
    {
        trap_frame_blocked = false;
        /* Moira captured SR before willExecute(). Change only NZVC in the frame
           RTE will pop, keeping the caller's X, trace bits and supervisor state. */
        if (exc == M68kException::LINEA && linea_nzvc >= 0)
        {
            const u32 sp = getA(7);
            if (trapRAM(sp, 2))
                write16(sp, (m68k_read16(ctx, sp) & 0xFFF0) | linea_nzvc);
        }
    }

    /* Enter in supervisor mode with the vector longword above the CPU frame. */
    void dispatchTrapCode(int vector)
    {
        if (!ts || trap_frame_blocked || linef.outcome == LineFStep::FAILED ||
            !isTrapCodeVector(vector))
            return;
        const bool line_f = vector == static_cast<int>(M68kException::LINEF);
        /* Leave a completed step's temporary entry for engFallback(). */
        if (line_f && linef.outcome == LineFStep::COMPLETED)
            return;
        ULONG shadow = m68k_task_shadow(ctx, ts->task);
        const ULONG trap = installedTrapCode(shadow);
        /* Report a real Line-F from the stub, with its original frame. */
        if (line_f && !trap)
            return;
        /* engSetPC() prefetches two words. */
        if (!trap || (trap & 1) || !trapRAM(trap, 4))
        {
            reportFault();
            return;
        }

        u32 sp = getA(7);
        /* Recheck the actual frame span before pushing the vector. */
        if (sp >= trap_frame_top || !trapStackFits(trap_frame_top, trap_frame_top - sp, shadow, true))
        {
            trapStackFault(static_cast<unsigned>(vector));
            return;
        }

        sp -= 4;
        m68k_write32_raw(ctx, sp, static_cast<u32>(vector));
        setA(7, sp);
        engSetPC(trap);
    }

    void didJumpToVector(int vector, u32 addr) override
    {
        restoreLineAVector();
        if (!ts)
            return;                         /* an input callback stops at its exception */
        ULONG target = m68k_chipset_irq_vector(ctx, vector, addr);
        if (target != addr)
            engSetPC(target);
        else if (target == M68KEMU_IRQ_STUB && vector > 24 && vector <= 24 + M68KEMU_IRQ_LEVELS)
            m68k_chipset_irq_start(ctx, vector - 24);
        else if (addr == M68KEMU_FAULT_STUB)
            dispatchTrapCode(vector);
    }

    void stepChipsetIRQ()
    {
        ULONG pc = getPC0();
        if (pc != M68KEMU_IRQ_FIRST && pc != M68KEMU_IRQ_RETURN)
            return;

        unsigned level = (getSR() >> 8) & 7;
        if (!level || level > M68KEMU_IRQ_LEVELS)
            return;

        struct Task *me = FindTask(NULL);
        const struct M68KChipset &chip = ctx->chipset;
        const struct M68KIrqDispatch &irq = chip.irq[level];
        auto foreign_dispatch = [&] {
            return (chip.irq_active & (1U << level)) && irq.owner && irq.owner != me;
        };
        /* A server may have yielded. Check the owner again if waiting for
           the engine gives another task a turn. */
        if (foreign_dispatch() || (ctx->eng_active && ctx->eng_caller != me &&
                                  (!m68k_eng_wait_idle(ctx) || foreign_dispatch())))
        {
            engSetPC(M68KEMU_IRQ_EXIT);
            return;
        }

        /* Exec ends a server chain on the Z flag after jsr (a5). */
        struct M68KIrqCall call;
        ULONG claimed = pc == M68KEMU_IRQ_RETURN && !(getSR() & 0x0004);
        if (!m68k_chipset_irq_next(ctx, level, claimed, &call))
        {
            engSetPC(M68KEMU_IRQ_EXIT);
            return;
        }
        setD(0, 0);
        setD(1, call.mask);
        setA(0, M68KEMU_CUSTOM_BASE);
        setA(1, call.data);
        setA(5, call.code);
        setA(6, ctx->m68k_sysbase);
        engSetPC(M68KEMU_IRQ_CALL);
    }

    bool pollChipsetIRQ(bool poll_clock, ULONG irq_stack = 0)
    {
        /* Most instructions have nothing to deliver. Without a clock poll,
           a level in service or a stub address, the slow path would find no
           request that is both pending and enabled: bit 14 is the master
           enable in INTENA but a level 6 request in INTREQ, so it counts. */
        const struct M68KChipset *chip = &ctx->chipset;
        BOOL irq_here = m68k_chipset_irq_active_for(chip, FindTask(NULL));
        if (!poll_clock && !irq_here && !(chip->intena & chip->intreq & 0x7FFF))
        {
            ULONG pc = getPC0();
            if (pc != M68KEMU_IRQ_FIRST && pc != M68KEMU_IRQ_RETURN)
            {
                reg.ipl = 0;
                setIPL(0);
                return false;
            }
        }
        stepChipsetIRQ();
        UBYTE level = m68k_chipset_poll_irq(ctx, poll_clock, poll_clock ? getSR() : 0);
        if (level && level != getIPL() && !(getSR() & 0x2000) && irq_stack)
            setISP(irq_stack);
        /* Dropping the external level also discards the previous sample.
           An eligible request is reported again at the next poll. */
        if (!level)
            reg.ipl = 0;
        setIPL(level);
        return level != 0 || m68k_chipset_irq_active_for(chip, FindTask(NULL));
    }

    /* Check at each outer loop boundary, even when the periodic yield is
       not due. A callback leaves this request for its enclosing loop. */
    void engYieldWaiters()
    {
        if (!ctx->eng_yield_needed || ctx->faulted)
            return;
        if (ctx->forbid || ctx->disable || m68k_chipset_irq_active_for(&ctx->chipset, FindTask(NULL)) ||
            ctx->gil.depth != 1)
            return;
        ctx->eng_yield_needed = FALSE;
        m68k_gil_yield(ctx);
    }

    ULONG runGuestInstructions(bool irq_pending)
    {
        if (ctx->faulted || taskRemoved())
            return 0;
        ULONG retired;
        if (ctx->eng_run && engSlice(irq_pending, retired))
            return retired;
        if (engFallback())
            return 1;
        /* a Line-F step that only took a held FPU exception ran nothing,
           as the engine's run counts nothing for it either */
        if (ctx->eng_run)
            ctx->eng_interp--;
        return 0;
    }

    /*
     * willExecute is called BEFORE Moira processes the LINEA exception.
     * After we return, Moira will:
     *   1. Stack a format 0 frame with PC0 on the LC040
     *   2. Jump through vector 10 at offset 0x28 from the masked VBR
     *
     * For a library call the code got here via JSR -offset(A6), which already pushed
     * the return address onto the stack. So the stack currently has:
     *   [SP] = return address from JSR
     *
     * Strategy:
     *   - Pop the JSR return address from the stack
     *   - Run the thunk, set D0 and save NZVC for didExecute()
     *   - Set reg.pc0 = return_addr so Moira pushes return_addr
     *     in the 68020 exception frame (68000 uses reg.pc-2 instead,
     *     so we also set reg.pc = return_addr + 2 for compatibility)
     *   - LINEA vector points to an RTE instruction at M68KEMU_RTE_ADDR
     *   - RTE pops the exception frame -> resumes at return_addr
     */
    void willExecute(M68kException exc, u16 vector) override
    {
        cancelMmuMovec();
        div_word.active = false;
        /* Moira's LC040 uses format 2 for these traps and format 0 otherwise. */
        const u32 format = (exc == M68kException::DIVIDE_BY_ZERO ||
                            exc == M68kException::CHK || exc == M68kException::TRAPV) ? 2 : 0;
        prepareException(exc, vector, format, false);
    }

    void prepareException(M68kException exc, u16 vector, u32 format, bool engine)
    {
        trap_frame_blocked = false;
        if (!ts && exc != M68kException::LINEA)
        {
            failInput("CPU exception");
            return;
        }
        /* Moira has selected the instruction. For a step that completed
           or failed, Moira's Line-F entry follows and engFallback() takes
           it back: nothing else of an exception happens here. */
        if (exc == M68kException::LINEF && cpuModel == Model::M68LC040 &&
            (getIRD() & 0xFE00) == 0xF200 && engFPU())
        {
            LineFStep outcome = engStepLineF(getIRD());
            if (outcome != LineFStep::NONE)
            {
                if (!engKeepLineF(outcome) && outcome != LineFStep::FAILED)
                    engFault("could not borrow the Line-F vector", getPC0(), getIRD(), "");
                return;
            }
        }
        if (exc == M68kException::FORMAT_ERROR && engRTEFormat3() &&
            engKeepLineF(LineFStep::RTE_FORMAT3, 14))
            return;

        if (exc != M68kException::LINEA)
        {
            /* a program may point VBR at its own table (CPU probes do) */
            ULONG slot = vectorSlot(static_cast<ULONG>(vector));
            ULONG vec = m68k_read32(ctx, slot);

            ctx->last_exc = (ULONG)exc;
            ctx->last_exc_pc = getPC0();

            /* Keep the default skip for unsupported MOVEC selectors. The LC040
               MMU registers are handled in executeInsn(). */
            if (exc == M68kException::ILLEGAL &&
                (vec == 0 || vec == M68KEMU_RTE_ADDR || vec == M68KEMU_SKIP4_STUB || vec == M68KEMU_FAULT_STUB))
            {
                const u16 op = m68k_read16(ctx, getPC0());
                const bool movec = op == 0x4E7A || op == 0x4E7B;
                const u16 ext = (movec) ? m68k_read16(ctx, getPC0() + 2) : 0;
                if (movec && (cpuModel != Model::M68LC040 || mmuMovecIndex(ext) < 0))
                {
                    if (op == 0x4E7A)
                    {
                        if (ext & 0x8000) setA((ext >> 12) & 7, 0); else setD((ext >> 12) & 7, 0);
                    }
                    /* The frame about to be written takes its PC from pc0:
                       point it past the 4-byte MOVEC and return through the
                       plain RTE, as a thunk return does. */
                    {
                        u32 next = getPC0() + 4;
                        setPC0(next);
                        setPC(next + 2);
                    }
                    pokeVectorSlot(slot, M68KEMU_RTE_ADDR);
                }
                else
                    pokeVectorSlot(slot, M68KEMU_FAULT_STUB);
            }
            /* The 68040 cache instructions trap as F-line in the core: there
               are no caches to flush, so CINV and CPUSH do nothing, and
               MOVE16 copies its 16-byte line. A program's own F-line handler
               (an FPU emulator) still gets the rest. */
            else if (exc == M68kException::LINEF &&
                     (vec == 0 || vec == M68KEMU_RTE_ADDR || vec == M68KEMU_SKIP4_STUB || vec == M68KEMU_FAULT_STUB))
            {
                if (emulate040(getPC0()))
                    pokeVectorSlot(slot, M68KEMU_RTE_ADDR);
                else
                    pokeVectorSlot(slot, M68KEMU_FAULT_STUB);
            }
            else if (vec == 0)
                pokeVectorSlot(slot, M68KEMU_FAULT_STUB);

            prepareTrapFrame(vector, format, engine);
            if (ctx->trace_calls && ctx->trace_exc < 40)
            {
                ctx->trace_exc++;
                bug("[m68kemu] TRACE exception %d vector %u at PC %08x SP %08x\n",
                    (int)exc, (unsigned)vector, (unsigned)getPC0(), (unsigned)getA(7));
                if (ctx->trace_exc == 1)
                {
                    ULONG i;
                    bug("[m68kemu] TRACE last instructions (pc: opcode words):\n");
                    for (i = 0; i < 512; i++)
                    {
                        ULONG pc = ctx->pc_ring[(ctx->pc_ring_pos + i) & 511];
                        bug("[m68kemu]   %08x: %04x %04x %04x\n", (unsigned)pc,
                            (unsigned)m68k_read16(ctx, pc), (unsigned)m68k_read16(ctx, pc + 2),
                            (unsigned)m68k_read16(ctx, pc + 4));
                    }
                    bug("[m68kemu]   stack: %08x %08x %08x %08x %08x %08x\n",
                        (unsigned)m68k_read32(ctx, getA(7)), (unsigned)m68k_read32(ctx, getA(7) + 4),
                        (unsigned)m68k_read32(ctx, getA(7) + 8), (unsigned)m68k_read32(ctx, getA(7) + 12),
                        (unsigned)m68k_read32(ctx, getA(7) + 16), (unsigned)m68k_read32(ctx, getA(7) + 20));
                    bug("[m68kemu]   SR %04x vectors 2-15:", (unsigned)getSR());
                    for (i = 2; i < 16; i++)
                        bug(" %08x", static_cast<unsigned>(m68k_read32(ctx, vectorSlot(i))));
                    bug("\n");
                    {
                        ULONG h = m68k_read32(ctx, slot);
                        bug("[m68kemu]   handler %08x:", (unsigned)h);
                        for (i = 0; i < 16; i++)
                            bug(" %04x", (unsigned)m68k_read16(ctx, h + i * 2));
                        bug("\n");
                    }
                }
            }
            return;
        }

        linea_target = M68KEMU_RTE_ADDR;
        linea_nzvc = -1;
        handleLineA();
        borrowLineAVector(linea_target);
    }

    /* Library calls use the RTE or the Supervisor trampoline. Only an
       unclaimed instruction needs the fault stub as a fallback. */
    void handleLineA()
    {
        u32 pc = getPC0();

        if (pc == M68KEMU_FAULT_STUB)
        {
            if (ts)
                reportFault();
            else
                failInput("reached the exception fault stub");
            return;
        }

        /* Dispatch from a projected jump table or its original thunk entries. */
        for (UWORD i = 0; i < ctx->num_libs; i++)
        {
            struct M68KFakeLibBase *lib = &ctx->libs[i];
            ULONG vector_pc = pc;

            if (lib->original_thunks && pc >= lib->original_thunks &&
                pc - lib->original_thunks < lib->num_vectors * 2u &&
                !((pc - lib->original_thunks) & 1))
                vector_pc = lib->m68k_addr -
                    ((pc - lib->original_thunks) / 2 + 1) * M68K_JT_SLOT_SIZE;

            if (vector_pc >= lib->jt_start && vector_pc < lib->m68k_addr)
            {
                ULONG lvo_offset = lib->m68k_addr - vector_pc;

                if (!ts)
                {
                    inputThunk(*lib, lvo_offset);
                    return;
                }
                m68k_sync_windowptr(ctx);

                /* CacheClearU(), CacheClearE(), CacheControl(): the program
                   says it wrote code, an engine translates it again */
                if (ctx->eng_domain && (lvo_offset == 636 || lvo_offset == 642 || lvo_offset == 648) &&
                    !strcmp(lib->name, "exec.library"))
                    m68k_engine_invalidate(ctx);

                /* Search thunk table */
                for (ULONG j = 0; j < lib->num_thunks; j++)
                {
                    if (lib->thunks[j].lvo == lvo_offset && lib->thunks[j].thunk)
                    {
                        /* Pop JSR return address */
                        u32 sp = getA(7);
                        u32 ret_addr = m68k_read32(ctx, sp);
                        setA(7, sp + 4);

                        /* Run the thunk */
                        if (ctx->trace_calls) bug("[m68kemu] CALL %s LVO -%lu d0 %08x d1 %08x d2 %08x a0 %08x a1 %08x ret %08x from %08x %08x %08x\n", lib->name, lvo_offset, (unsigned)getD(0),
                            (unsigned)getD(1), (unsigned)getD(2), (unsigned)getA(0), (unsigned)getA(1), (unsigned)ret_addr,
                            (unsigned)ctx->pc_ring[(ctx->pc_ring_pos - 2) & 511], (unsigned)ctx->pc_ring[(ctx->pc_ring_pos - 3) & 511],
                            (unsigned)ctx->pc_ring[(ctx->pc_ring_pos - 4) & 511]);
                        void *prev_cpu = ts->cur_cpu;
                        ts->cur_cpu = static_cast<void *>(this);
                        ULONG in_d0 = getD(0), in_d1 = getD(1), in_a0 = getA(0), in_a1 = getA(1);
                        IPTR ret = lib->thunks[j].thunk(ctx, static_cast<void *>(this));
                        ts->cur_cpu = prev_cpu;
                        if (ctx->trace_end)
                        {
                            ULONG k = ctx->callring_pos++ & 2047;
                            ctx->callring[k].lib = lib->name; ctx->callring[k].lvo = lvo_offset;
                            ctx->callring[k].d0 = in_d0; ctx->callring[k].d1 = in_d1;
                            ctx->callring[k].a0 = in_a0; ctx->callring[k].a1 = in_a1;
                            ctx->callring[k].ret = (ULONG)ret; ctx->callring[k].from = ret_addr;
                        }
                        if (ctx->trace_calls) bug("[m68kemu]   -> %08lx\n", (unsigned long)ret);

                        if (ts->sv_redirect)
                        {
                            dispatchSupervisor(ret_addr);
                            return;
                        }

                        if ((ret >> 32) != 0 && (ret >> 32) != 0xFFFFFFFFUL)
                            ret = (ret >= (IPTR)ctx->mem && ret < (IPTR)ctx->mem + ctx->mem_size)
                                ? ret - (IPTR)ctx->mem          /* into the program's memory: its address */
                                : m68k_bptr_out(ctx, (BPTR)ret);
                        if (ts->tail_pc)
                        {
                            /* run 68k code (a library's init) as if the caller had
                               called it: its RTS returns to the caller with D0 */
                            u32 tsp = getA(7) - 4;
                            m68k_write32(ctx, tsp, ret_addr);
                            setA(7, tsp);
                            setD(0, ts->tail_d0);
                            setA(0, ts->tail_a0);
                            setA(6, ts->tail_a6);
                            ret_addr = ts->tail_pc;
                            ts->tail_pc = 0;
                        }
                        else
                            setThunkResult(static_cast<u32>(ret));

                        /*
                         * Set PC so Moira pushes ret_addr in the exception frame.
                         * 68020: pushes reg.pc0 directly.
                         * 68000: pushes reg.pc - 2.
                         */
                        setPC0(ret_addr);
                        setPC(ret_addr + 2);
                        return;
                    }
                }

                /* Try generated thunks as fallback */
                for (ULONG j = 0; j < lib->num_gen_thunks; j++)
                {
                    if (lib->gen_thunks[j].lvo == lvo_offset && lib->gen_thunks[j].thunk)
                    {
                        u32 sp = getA(7);
                        u32 ret_addr = m68k_read32(ctx, sp);
                        setA(7, sp + 4);
                        if (ctx->trace_calls) bug("[m68kemu] GEN %s LVO -%lu d0 %08x d1 %08x d2 %08x a0 %08x a1 %08x ret %08x from %08x %08x %08x\n", lib->name, lvo_offset, (unsigned)getD(0),
                            (unsigned)getD(1), (unsigned)getD(2), (unsigned)getA(0), (unsigned)getA(1), (unsigned)ret_addr,
                            (unsigned)ctx->pc_ring[(ctx->pc_ring_pos - 2) & 511], (unsigned)ctx->pc_ring[(ctx->pc_ring_pos - 3) & 511],
                            (unsigned)ctx->pc_ring[(ctx->pc_ring_pos - 4) & 511]);
                        void *prev_cpu = ts->cur_cpu;
                        ts->cur_cpu = static_cast<void *>(this);
                        ULONG in_d0 = getD(0), in_d1 = getD(1), in_a0 = getA(0), in_a1 = getA(1);
                        IPTR ret = lib->gen_thunks[j].thunk(ctx, static_cast<void *>(this));
                        ts->cur_cpu = prev_cpu;
                        if (ret >= (IPTR)ctx->mem && ret < (IPTR)ctx->mem + ctx->mem_size && returns_arg_pointer(lib->name, lvo_offset))
                            ret -= (IPTR)ctx->mem;
                        if (ctx->trace_end)
                        {
                            ULONG k = ctx->callring_pos++ & 2047;
                            ctx->callring[k].lib = lib->name; ctx->callring[k].lvo = lvo_offset;
                            ctx->callring[k].d0 = in_d0; ctx->callring[k].d1 = in_d1;
                            ctx->callring[k].a0 = in_a0; ctx->callring[k].a1 = in_a1;
                            ctx->callring[k].ret = (ULONG)ret; ctx->callring[k].from = ret_addr;
                        }
                        if (ctx->trace_calls) bug("[m68kemu]   -> %08lx\n", (unsigned long)ret);

                        if (ts->sv_redirect)
                        {
                            dispatchSupervisor(ret_addr);
                            return;
                        }

                        /* a native pointer (an opaque object: VisualInfo, CxObj,
                           BOOPSI object...) does not fit in D0: hand out a handle */
                        if ((ret >> 32) != 0 && (ret >> 32) != 0xFFFFFFFFUL)
                            ret = (ret >= (IPTR)ctx->mem && ret < (IPTR)ctx->mem + ctx->mem_size)
                                ? ret - (IPTR)ctx->mem          /* into the program's memory: its address */
                                : m68k_bptr_out(ctx, (BPTR)ret);
                        setThunkResult(static_cast<u32>(ret));
                        setPC0(ret_addr);
                        setPC(ret_addr + 2);
                        return;
                    }
                }

                /* Unimplemented LVO — pop return addr, return 0 */
                {
                    u32 sp = getA(7);
                    u32 ret_addr = m68k_read32(ctx, sp);
                    setA(7, sp + 4);
                    setD(0, 0);
                    linea_nzvc = 4;     /* Z, as TST.L D0 */
                    setPC0(ret_addr);
                    setPC(ret_addr + 2);
                    m68k_log(ctx, "%s: %s function -%lu is not supported yet",
                             ctx->program_name[0] ? ctx->program_name : "68k program", lib->name, lvo_offset);
                }
                return;
            }
        }

        if (!ts)
        {
            failInput("unrecognized A-line instruction");
            return;
        }

        /* Leave PC0 at the opcode for the exception frame and the fault report. */
        ctx->last_exc = static_cast<ULONG>(M68kException::LINEA);
        ctx->last_exc_pc = pc;
        linea_target = M68KEMU_FAULT_STUB;
    }

    void cpuDidHalt() override
    {
        if (ts)
            m68k_program_stop(ctx, TRUE);
        else
            failInput("CPU halted");
    }
};

extern "C" {

/* The engine's accesses to the ranges of the map the host has to see: what
   the interpreter's own accesses do, on the CPU that makes them. pc is the
   instruction, for the messages of those functions. */
ULONG M68KEmu_EngineRead(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG pc, ULONG *value)
{
    AROSMoira *c = static_cast<AROSMoira *>(host_cpu);

    (void)host_domain;
    if (c->ctx->faulted || c->taskRemoved())
        return 1;
    c->setPC0(pc);
    *value = (width == 1) ? c->read8(addr) : c->read16(addr);
    return (c->ctx->faulted || c->taskRemoved()) ? 1 : 0;
}

ULONG M68KEmu_EngineWrite(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG value, ULONG pc)
{
    AROSMoira *c = static_cast<AROSMoira *>(host_cpu);

    (void)host_domain;
    if (c->ctx->faulted || c->taskRemoved())
        return 1;
    c->setPC0(pc);
    if (width == 1)
        c->write8(addr, (u8)value);
    else
        c->write16(addr, (u16)value);
    return (c->ctx->faulted || c->taskRemoved()) ? 1 : 0;
}

ULONG M68KEmu_GetD(void *cpu, int n) { return static_cast<AROSMoira *>(cpu)->getD(n); }
ULONG M68KEmu_GetA(void *cpu, int n) { return static_cast<AROSMoira *>(cpu)->getA(n); }

/* Call 68k code from native code, the way a library calls a program's hook:
   regs holds D0-D7/A0-A6 on entry, the result is D0. The code runs on its own
   CPU over the program's memory, on the stack below the caller's (outer_cpu,
   or the callback stack when there is none), until it returns. */
static ULONG call68k(struct M68KEmuContext *ctx, AROSMoira *outer, ULONG entry,
                    const ULONG regs[15], unsigned ipl, UWORD *return_sr = nullptr)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    ULONG sp, d0;
    AROSMoira *cp;

    if (m68k_task_removed(ctx))
        return 0;
    if (!entry || (entry & 1) || entry >= ctx->mem_size || ctx->mem_size - entry < 4 || ts->nest_depth >= M68KEMU_MAX_NEST)
        return 0;
    /* a CPU per nesting level of this task, made once: one is too big for the task's stack */
    if (!(cp = static_cast<AROSMoira *>(ts->nest_cpu[ts->nest_depth])))
    {
        void *m = AllocVec(sizeof(AROSMoira), MEMF_ANY | MEMF_CLEAR);
        if (!m)
            return 0;
        cp = new (m) AROSMoira(ctx);
        cp->setModel(Model::M68LC040);
        ts->nest_cpu[ts->nest_depth] = cp;
    }
    AROSMoira &c = *cp;
    if (outer)
        sp = (outer->getA(7) - 256) & ~3u;
    else
    {
        if (!ctx->cb_stack_top)
        {
            ULONG s = M68KEmu_HeapAlloc(ctx, 32768, 0);
            if (!s)
                return 0;
            ctx->cb_stack_top = s + 32768;
        }
        sp = ctx->cb_stack_top - 16;
    }
    if (sp < 64 || sp > ctx->mem_size)
        return 0;

    /* A caller such as the Wait IRQ loop may already own a dispatch. */
    struct Task *const task = FindTask(NULL);
    const unsigned irq_on_entry = m68k_chipset_irq_task_levels(&ctx->chipset, task);
    c.startNested(entry, sp, regs, 0x2000 | (ipl << 8));
    if (outer)
        c.setVBR(outer->getVBR());
    c.engBeginCallbackFPU(outer);

    ts->nest_depth++;
    unsigned long count = 0;
    bool poll_clock = true;
    while (!c.nested_done && c.engCanRun())
    {
        bool irq_pending = c.pollChipsetIRQ(poll_clock);
        ULONG pc = c.getPC0();
        if (pc >= ctx->mem_size)
        {
            m68k_log(ctx, "%s: a callback jumped to %08lx outside its memory",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)pc);
            c.engEndCallbackFPU();
            ts->nest_depth--;
            m68k_chipset_irq_task_drop_levels(ctx, task, ~irq_on_entry);
            return 0;
        }
        ctx->pc_ring[ctx->pc_ring_pos++ & 511] = pc;
        unsigned long before = count;
        count += c.runGuestInstructions(irq_pending);
        poll_clock = (before >> 10) != (count >> 10);
    }
    c.engEndCallbackFPU();
    ts->nest_depth--;
    m68k_chipset_irq_task_drop_levels(ctx, task, ~irq_on_entry);
    if (return_sr && c.nested_returned && !ctx->faulted)
        *return_sr = c.getSR();
    d0 = c.getD(0);
    return d0;
}

ULONG M68KEmu_Call68k(struct M68KEmuContext *ctx, void *outer_cpu, ULONG entry, const ULONG regs[15])
{
    auto *outer = static_cast<AROSMoira *>(outer_cpu);
    return call68k(ctx, outer, entry, regs, outer ? (outer->getSR() >> 8) & 7 : 0);
}

/* QBlit continuations return in the condition codes of a level-3 callback. */
BOOL M68KEmu_CallBlitNode(struct M68KEmuContext *ctx, void *outer_cpu, ULONG entry,
                         const ULONG regs[15])
{
    auto *outer = static_cast<AROSMoira *>(outer_cpu);
    unsigned ipl = outer ? (outer->getSR() >> 8) & 7 : 0;
    const UWORD zero_flag = 1U << 2;
    UWORD sr = zero_flag;

    call68k(ctx, outer, entry, regs, ipl > 3 ? ipl : 3, &sr);
    return (sr & zero_flag) == 0;
}

void M68KEmu_ServiceWaitIRQs(struct M68KEmuContext *ctx, void *cpu)
{
    auto *outer = static_cast<AROSMoira *>(cpu);
    ULONG vbr = outer ? outer->getVBR() : 0;
    unsigned ipl = outer ? (outer->getSR() >> 8) & 7 : 0;

    /* The outer CPU is inside a native thunk. Run the server chain on
       this task's nested CPU with the IRQ's supervisor IPL. As in Exec,
       a server claims the chain by returning with the Z flag clear. */
    const UWORD zero_flag = 1U << 2;
    for (unsigned n = 0; n < 4 && !ctx->faulted && !m68k_task_removed(ctx); n++)
    {
        unsigned level = m68k_chipset_wait_irq(ctx, vbr, ipl);
        if (!level)
            break;
        struct M68KIrqCall call;
        ULONG result = 0;
        while (!m68k_task_removed(ctx) &&
               (!ctx->eng_active || ctx->eng_caller == FindTask(NULL) || m68k_eng_wait_idle(ctx)) &&
               m68k_chipset_irq_next(ctx, level, result, &call))
        {
            ULONG regs[15] = {0};
            regs[1] = call.mask;
            regs[8] = M68KEMU_CUSTOM_BASE;
            regs[9] = call.data;
            regs[13] = call.code;
            regs[14] = ctx->m68k_sysbase;
            UWORD sr = zero_flag;
            call68k(ctx, outer, call.code, regs, level, &sr);
            result = (sr & zero_flag) == 0;
        }
    }
}

#define INPUT_STACK_SIZE 8192

BOOL M68KEmu_PrepareInputCallback(struct M68KEmuContext *ctx)
{
    if (ctx->input_cpu)
        return TRUE;
    void *mem = AllocVec(sizeof(AROSMoira), MEMF_ANY | MEMF_CLEAR);
    if (!mem)
        return FALSE;
    ctx->input_stack = M68KEmu_HeapAlloc(ctx, INPUT_STACK_SIZE, 0);
    if (!ctx->input_stack)
    {
        FreeVec(mem);
        return FALSE;
    }
    AROSMoira *cpu = new (mem) AROSMoira(ctx, true);
    cpu->setModel(Model::M68LC040);
    ctx->input_cpu = cpu;
    return TRUE;
}

static ULONG input_sp(const struct M68KEmuContext *ctx)
{
    return ctx->input_stack + INPUT_STACK_SIZE - 16;
}

BOOL M68KEmu_CallSlider(struct M68KEmuContext *ctx, ULONG entry, ULONG gadget, WORD level, ULONG *result)
{
    ULONG regs[15] = {0};
    ULONG sp = input_sp(ctx);

    /* startNested pushes the return address below the two C argument slots. */
    m68k_write32(ctx, sp, gadget);
    m68k_write32(ctx, sp + 4, (ULONG)(LONG)level);
    regs[14] = ctx->m68k_sysbase;
    return M68KEmu_CallInputCallback(ctx, entry, regs, result);
}

BOOL M68KEmu_CallInputCallback(struct M68KEmuContext *ctx, ULONG entry, const ULONG regs[15], ULONG *result)
{
    AROSMoira *cpu = static_cast<AROSMoira *>(ctx->input_cpu);

    cpu->startNested(entry, input_sp(ctx), regs);
    for (unsigned i = 0; i < 8192 && !cpu->input_failure && !ctx->faulted; i++)
    {
        if (cpu->nested_done)
        {
            *result = cpu->getD(0);
            return TRUE;
        }
        if (!m68k_in_mem(ctx, cpu->getPC0(), 2))
        {
            cpu->failInput("PC outside the program's memory");
            break;
        }
        cpu->executeInsn();
    }
    if (!cpu->input_failure && !ctx->faulted)
        cpu->failInput("instruction budget exhausted");
    if (cpu->input_failure && !cpu->input_failure_logged)
    {
        cpu->input_failure_logged = true;
        m68k_log(ctx, "input handler callback failed (%s)", cpu->input_failure);
    }
    return FALSE;
}

void M68KEmu_FreeInputCallback(struct M68KEmuContext *ctx)
{
    if (ctx->input_cpu)
    {
        static_cast<AROSMoira *>(ctx->input_cpu)->~AROSMoira();
        FreeVec(ctx->input_cpu);
        ctx->input_cpu = nullptr;
        M68KEmu_HeapFree(ctx, ctx->input_stack, INPUT_STACK_SIZE);
        ctx->input_stack = 0;
    }
}

/* An input task waiting on the GIL has a short deadline. Check more often
   while a handler is installed, keeping the normal guest scheduling
   interval when there are no handlers. */
static inline bool gil_poll_due(const struct M68KEmuContext *ctx,
                                unsigned long before, unsigned long after)
{
    return (before >> 10) != (after >> 10) &&
           (ctx->input_handlers || (before >> 16) != (after >> 16));
}

/* Set up a task's first instruction and the return to its native runner.
   The stack pointer supplied by the caller is the value before the push. */
static void task_start(AROSMoira &c, ULONG entry, ULONG sp)
{
    struct M68KEmuContext *ctx = c.ctx;

    m68k_write32(ctx, sp - 4, NEST_SENTINEL);
    c.setA(7, sp - 4);
    c.setPC0(entry);
    c.setPC(entry);
    c.setIRD(m68k_read16(ctx, entry));
    c.setIRC(m68k_read16(ctx, entry + 2));
}

/* A task of the program has a CPU of its own and shares the program lock. */
static ULONG run_task(struct M68KEmuContext *ctx, ULONG entry, ULONG sp,
                      const ULONG regs[15], ULONG final)
{
    void *m = AllocVec(sizeof(AROSMoira), MEMF_ANY | MEMF_CLEAR);
    AROSMoira *cp;
    ULONG d0;
    unsigned long n = 0;
    bool poll_clock = true;

    if (!m)
        return 0;
    cp = new (m) AROSMoira(ctx);
    AROSMoira &c = *cp;
    c.setModel(Model::M68LC040);
    c.reset();
    c.setSR(0x2000);
    for (int i = 0; i < 8; i++)
        c.setD(i, regs[i]);
    for (int i = 0; i < 7; i++)
        c.setA(i, regs[8 + i]);
    task_start(c, entry, sp);
    c.nested = true;
    if (c.ts != &ctx->orphan)
    {
        c.ts->stk_lower = c.ts->stk_upper = 0;
        c.ts->run_cpu = cp;
    }
    c.ts->running = TRUE;
    {
        ULONG mproc = m68k_process_of(ctx, FindTask(NULL));
        if (!m68k_is_exec_task(ctx, mproc))
            m68k_task_stack(ctx, mproc, FindTask(NULL));
    }
    while (c.ts->running && !ctx->faulted && !c.taskRemoved())
    {
        if (c.nested_done)
        {
            if (!final || !c.nested_returned)
                break;
            sp = c.getA(7);
            if ((sp & 1) || sp < 4 || !m68k_in_mem(ctx, sp - 4, 4) ||
                !m68k_write_allowed(ctx, sp - 4))
            {
                m68k_program_stop(ctx, TRUE);
                break;
            }
            /* A normal return transfers to finalPC with the same registers.
               RemTask and faults stop the CPU without entering finalPC. */
            c.nested_done = c.nested_returned = c.eng_hold = false;
            task_start(c, final, sp);
            final = 0;
        }
        bool irq_pending = c.pollChipsetIRQ(poll_clock);
        ULONG pc = c.getPC0();
        if (pc >= ctx->mem_size)
        {
            m68k_log(ctx, "%s: a process jumped to %08lx outside its memory",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)pc);
            m68k_program_stop(ctx, TRUE);
            break;
        }
        unsigned long before = n;
        n += c.runGuestInstructions(irq_pending);
        if (c.taskRemoved())
            break;
        poll_clock = (before >> 10) != (n >> 10);
        if (gil_poll_due(ctx, before, n))
            m68k_gil_yield(ctx);
        else
            c.engYieldWaiters();
    }
    d0 = c.getD(0);
    m68k_chipset_irq_task_drop(ctx, FindTask(NULL));
    if (c.ts != &ctx->orphan)
    {
        c.ts->run_cpu = NULL;
        c.ts->stk_lower = c.ts->stk_upper = 0;
    }
    c.~AROSMoira();
    FreeVec(m);
    return d0;
}

ULONG M68KEmu_RunTask(struct M68KEmuContext *ctx, ULONG entry, ULONG stacktop, const ULONG regs[15])
{
    ULONG sp = (stacktop - M68KEMU_CHILD_STACK_RESERVE) & ~3u;

    if (!m68k_in_mem(ctx, entry, 4))
        return 0;
    return run_task(ctx, entry, sp, regs, 0);
}

void M68KEmu_RunExecTask(struct M68KEmuContext *ctx, ULONG entry, ULONG final, ULONG sp,
                        const ULONG regs[15])
{
    run_task(ctx, entry, sp, regs, final);
}

/* dos Exit(): the task whose CPU calls it ends - a process of the program,
   or the program itself */
void M68KEmu_StopCpu(struct M68KEmuContext *ctx, void *cpu)
{
    AROSMoira *c = static_cast<AROSMoira *>(cpu);

    if (c->nested)
        c->nested_done = true;
    else
        m68k_program_stop(ctx, FALSE);
}

void M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{
    (void)ctx;
    for (int i = 0; i < M68KEMU_MAX_NEST; i++)
        if (ts->nest_cpu[i])
        {
            static_cast<AROSMoira *>(ts->nest_cpu[i])->~AROSMoira();
            FreeVec(ts->nest_cpu[i]);
            ts->nest_cpu[i] = NULL;
        }
}
void  M68KEmu_SetD(void *cpu, int n, ULONG val) { static_cast<AROSMoira *>(cpu)->setD(n, (u32)val); }
void  M68KEmu_SetA(void *cpu, int n, ULONG val) { static_cast<AROSMoira *>(cpu)->setA(n, (u32)val); }
ULONG M68KEmu_GetVBR(void *cpu) { return cpu ? static_cast<AROSMoira *>(cpu)->getVBR() : 0; }
UWORD M68KEmu_GetSR(void *cpu) { return cpu ? static_cast<AROSMoira *>(cpu)->getSR() : 0; }
void  M68KEmu_SetSR(void *cpu, UWORD val) { static_cast<AROSMoira *>(cpu)->setSR((u16)val); }
void  M68KEmu_SetPC(void *cpu, ULONG val) { static_cast<AROSMoira *>(cpu)->setPC((u32)val); }

static void install_chipset_irq(struct M68KEmuContext *ctx)
{
    /* The host selects a callback at IRQ_FIRST and IRQ_RETURN. Keep
       the call and exception return on this CPU so a higher IPL can
       preempt the handler and the original frame remains intact. */
    static const u16 stub[] = {
        0x48E7, 0xFFFE,      /* movem.l d0-d7/a0-a6,-(sp) */
        0x4E71,              /* IRQ_FIRST */
        0x4E95,              /* IRQ_CALL: jsr (a5) */
        0x4E71,              /* IRQ_RETURN */
        0x4CDF, 0x7FFF,      /* IRQ_EXIT: movem.l (sp)+,d0-d7/a0-a6 */
        0x4E73               /* rte */
    };
    for (unsigned i = 0; i < sizeof(stub) / sizeof(stub[0]); i++)
        m68k_write16(ctx, M68KEMU_IRQ_STUB + i * 2, stub[i]);
    for (unsigned level = 1; level <= M68KEMU_IRQ_LEVELS; level++)
        m68k_write32(ctx, (24 + level) * 4, M68KEMU_IRQ_STUB);
}

LONG M68KEmu_Execute(struct M68KEmuContext *ctx)
{
    if (ctx->trace_calls || ctx->trace_after_msg || ctx->trace_end)
        m68k_watchdog_start(ctx);
    m68k_ts_main(ctx);
    AROSMoira cpu(ctx);
    cpu.setModel(Model::M68LC040);          /* Moira has no FPU: F-line instructions trap as on an LC040 */

    m68k_write32(ctx, 0, ctx->stack_top);
    m68k_write32(ctx, 4, ctx->entry_point);
    cpu.reset();

    /* Restore AbsExecBase at address 4 */
    m68k_write32(ctx, 4, ctx->m68k_sysbase);

    /* Start at the virtual Exec's interrupt settings, after hardware reset. */
    cpu.setSR(cpu.getSR() & ~0x0700);
    m68k_chipset_start(ctx);

    /* A user stack, should anything drop the CPU to user mode: reset leaves
       the user stack pointer at 0 */
    {
        ULONG usp = M68KEmu_HeapAlloc(ctx, 16384, 0);
        if (usp)
            cpu.setUSP(usp + 16384);
    }

    /* Write RTE at M68KEMU_RTE_ADDR for LINEA exception return */
    m68k_write16(ctx, M68KEMU_RTE_ADDR, M68K_OP_RTE);

    /* Supervisor trampoline at SV_TRAMP_ADDR:
       ADDQ.L #8,SP   (508F)  — skip Moira's 68020 exception frame
       JMP    (A5)     (4ED5)  — jump to user function in supervisor mode */
    m68k_write16(ctx, SV_TRAMP_ADDR,     M68K_OP_ADDQ8_SP);
    m68k_write16(ctx, SV_TRAMP_ADDR + 2, M68K_OP_JMP_A5);

    /* Set LINEA exception vector to M68KEMU_RTE_ADDR */
    m68k_write32(ctx, M68K_VEC_LINEA, M68KEMU_RTE_ADDR);

    /* Push sentinel return address */
    u32 sp = cpu.getA(7);
    sp -= 4;
    m68k_write32(ctx, sp, SENTINEL_ADDR);
    cpu.setA(7, sp);

    /* AROS_PROCH entry: A0=argptr, D0=argsize, A6=SysBase */
    cpu.setA(0, ctx->m68k_argptr);
    cpu.setD(0, ctx->m68k_argsize);
    cpu.setA(6, ctx->m68k_sysbase);

    {
        /* addq.l #4,2(sp); rte */
        m68k_write16(ctx, M68KEMU_SKIP4_STUB,     0x586F);
        m68k_write16(ctx, M68KEMU_SKIP4_STUB + 2, 0x0002);
        m68k_write16(ctx, M68KEMU_SKIP4_STUB + 4, 0x4E73);
        /* A-line the dispatcher recognises as "unhandled exception" */
        m68k_write16(ctx, M68KEMU_FAULT_STUB, 0xA0FF);
        for (unsigned v = 2; v < 48; v++)
            if (v != 10)    /* LINEA already points to RTE */
                m68k_write32(ctx, v * 4, M68KEMU_FAULT_STUB);
        install_chipset_irq(ctx);
        ctx->irq_stack_top = M68KEmu_HeapAlloc(ctx, 8192, 0);
        if (ctx->irq_stack_top)
            ctx->irq_stack_top += 8192;
    }

    ctx->running = TRUE;
    ctx->exit_code = 0;
    ctx->low_guard = TRUE;
    m68k_gil_obtain(ctx);
    cpu.ts->run_cpu = &cpu;

    /* M68KEMU_CPU is set: say what runs the program. With "jit" the program
       does not run without an engine CPU; with "auto" the interpreter does. */
    bool eng_refused = false;
    if (ctx->eng_mode)
    {
        const char *name = m68k_engine_name(ctx);
        const char *mode = ctx->eng_mode == M68KCPU_ENGINE ? "jit" : ctx->eng_mode == M68KCPU_AUTO ? "auto" : "interpreter";

        if (ctx->eng_run && !cpu.engAttach())
        {
            ctx->eng_run = FALSE;
            ctx->eng_why = "the engine could not make a CPU";
            if (ctx->eng_mode == M68KCPU_ENGINE)
            {
                m68k_engine_say(ctx, "%s: M68KEMU_CPU is jit and %s; the program is not run", name, ctx->eng_why);
                ctx->running = FALSE;
                ctx->eng_refused = TRUE;            /* RunHunk and RunFile give the error code */
                eng_refused = true;
            }
        }
        if (ctx->eng_run)
            m68k_engine_note(ctx, "%s runs on %s, interface %lu.%lu%s, "
                "with the interpreter for what it leaves (M68KEMU_CPU is %s)",
                name, reinterpret_cast<const char *>(ctx->eng_ops->name), (unsigned long)ctx->eng_ops->abi_major,
                (unsigned long)ctx->eng_ops->abi_minor,
                ctx->eng_host.fpu_profile == M68KENG_FPU_PROFILE_68040 ? " with the MC68040 FPU" : "", mode);
        else if (!eng_refused)
            m68k_engine_note(ctx, "%s runs on the interpreter (M68KEMU_CPU is %s%s%s)", name, mode,
                ctx->eng_why ? ": " : "", ctx->eng_why ? ctx->eng_why : "");
    }

    /* Only now is the root CPU's auto fallback settled. All tasks share this word. */
    if (ctx->m68k_sysbase)
        m68k_write16(ctx, ctx->m68k_sysbase + M68K_EXECBASE_ATTNFLAGS,
                     (cpu.engFPU()) ? M68K_ATTNFLAGS_040FPU : M68K_ATTNFLAGS_LC040);

    if (ctx->running)
    {
        /* Startup can use ThisTask->pr_MsgPort before calling FindTask(). */
        struct Task *main_task = FindTask(NULL);

        if (ctx->m68k_proc && main_task->tc_Node.ln_Type == NT_PROCESS)
            m68k_process_of(ctx, main_task);
        m68k_wbstartup_queue(ctx);
    }

    if (ctx->trace_calls) bug("[m68kemu] TRACE core " __DATE__ " " __TIME__ " start entry %08x sp %08x argptr %08x argsize %u sysbase %08x\n",
        (unsigned)ctx->entry_point, (unsigned)sp, (unsigned)ctx->m68k_argptr,
        (unsigned)ctx->m68k_argsize, (unsigned)ctx->m68k_sysbase);
    {
        unsigned long icount = 0;
        bool poll_clock = true;
        while (ctx->running)
        {
            bool irq_pending = cpu.pollChipsetIRQ(poll_clock, ctx->irq_stack_top);
            ULONG pc = cpu.getPC0();
            ctx->pc_ring[ctx->pc_ring_pos++ & 511] = pc;
            if (m68k_read32(ctx, 4) != ctx->m68k_sysbase && ctx->low_trap_count < 8)
            {
                ULONG i;
                ctx->low_trap_count = 8;
                if (ctx->trace_calls)
                {
                bug("[m68kemu] TRACE AbsExecBase changed to %08x before PC %08x; last instructions:\n",
                    (unsigned)m68k_read32(ctx, 4), (unsigned)pc);
                for (i = 480; i < 512; i++)
                {
                    ULONG p = ctx->pc_ring[(ctx->pc_ring_pos + i) & 511];
                    bug("[m68kemu]   %08x: %04x %04x %04x\n", (unsigned)p,
                        (unsigned)m68k_read16(ctx, p), (unsigned)m68k_read16(ctx, p + 2),
                        (unsigned)m68k_read16(ctx, p + 4));
                }
                bug("[m68kemu]   mem0: %08x %08x %08x %08x\n", (unsigned)m68k_read32(ctx, 0),
                    (unsigned)m68k_read32(ctx, 4), (unsigned)m68k_read32(ctx, 8), (unsigned)m68k_read32(ctx, 12));
                }
                m68k_write32_raw(ctx, 4, ctx->m68k_sysbase);
            }
            if (pc >= ctx->mem_size && !ctx->pc_exit_dumped)
            {
                ULONG i;
                ctx->pc_exit_dumped = TRUE;
                m68k_log(ctx, "%s: jumped to %08x outside its memory, program stopped%s",
                    ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned)pc,
                    ctx->trace_calls ? "" : " (SetEnv M68KEMU_TRACE 1 for registers and the last instructions)");
                for (i = 448; i < 512 && ctx->trace_calls; i++)
                {
                    ULONG p = ctx->pc_ring[(ctx->pc_ring_pos + i) & 511];
                    bug("[m68kemu]   %08x: %04x %04x %04x\n", (unsigned)p,
                        (unsigned)m68k_read16(ctx, p), (unsigned)m68k_read16(ctx, p + 2),
                        (unsigned)m68k_read16(ctx, p + 4));
                }
                if (ctx->trace_calls) bug("[m68kemu]   D0 %08x D1 %08x A0 %08x A1 %08x A5 %08x A6 %08x SP %08x\n",
                    (unsigned)cpu.getD(0), (unsigned)cpu.getD(1), (unsigned)cpu.getA(0),
                    (unsigned)cpu.getA(1), (unsigned)cpu.getA(5), (unsigned)cpu.getA(6), (unsigned)cpu.getA(7));
                m68k_program_stop(ctx, TRUE);
                break;
            }
            unsigned long before = icount;
            icount += cpu.runGuestInstructions(irq_pending);
            ctx->icount_lo = (ULONG)icount;
            poll_clock = (before >> 10) != (icount >> 10);
            if (gil_poll_due(ctx, before, icount))
                m68k_gil_yield(ctx);
            else
                cpu.engYieldWaiters();
            if ((before >> 20) != (icount >> 20))
            {
                static ULONG lastpc = 0xFFFFFFFF;
                if (ctx->trace_calls) bug("[m68kemu] TRACE %lu instructions, PC %08x SP %08x D0 %08x A6 %08x SR %04x\n",
                    icount, (unsigned)cpu.getPC0(), (unsigned)cpu.getA(7),
                    (unsigned)cpu.getD(0), (unsigned)cpu.getA(6), (unsigned)cpu.getSR());
                lastpc = cpu.getPC0();
                (void)lastpc;
            }
        }
        if (ctx->trace_calls) bug("[m68kemu] program ended after %lu instructions, D0 %08x, %lu VBLs\n", icount, (unsigned)cpu.getD(0),
            (unsigned long)ctx->chipset.vbl_count);
    }

    ctx->exit_code = (LONG)cpu.getD(0);
    if (ctx->eng_fault)
        ctx->exit_code = 20;                /* the engine failed: not whatever D0 held */
    if (eng_refused)
        ctx->exit_code = -1;
    m68k_chipset_irq_task_drop(ctx, FindTask(NULL));
    m68k_input_task_end(ctx);
    cpu.engDrop();                          /* the engine's CPU goes before this task's state */
    m68k_engine_report(ctx);
    cpu.ts->run_cpu = NULL;
    m68k_ts_drop(ctx);
    m68k_gil_release(ctx);
    if (ctx->trace_end)
    {
        bug("[m68kemu] %s ended with D0 %ld after %lu library calls:\n",
            ctx->program_name[0] ? ctx->program_name : "68k program", (long)ctx->exit_code,
            (unsigned long)ctx->callring_pos);
        m68k_dump_callring(ctx);
    }
    m68k_watchdog_stop(ctx);
    return ctx->exit_code;
}

} /* extern "C" */
