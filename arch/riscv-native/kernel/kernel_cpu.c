/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: CPU-level task switching for the native riscv kernels.

    cpu_Switch() saves the interrupted context (the trap frame) into the
    current task's register frame; cpu_Dispatch() selects the next task
    and loads its register frame into the trap frame - the trap exit
    path then resumes the new task.
*/

#include <aros/symbolsets.h>
#include <exec/execbase.h>
#include <exec/tasks.h>
#include <proto/exec.h>

#include <aros/riscv/cpucontext.h>
#include <asm/cpu.h>

#include <hardware/intbits.h>

#include <kernel_base.h>
#include <kernel_debug.h>
#include <kernel_intr.h>
#include <kernel_scheduler.h>

#include "etask.h"

#include "kernel_riscv.h"
#include "kernel_cpu.h"

#define AROS_NO_ATOMIC_OPERATIONS
#include <exec_platform.h>

/*
 * Copy the volatile part of a context: the x registers, pc and sr.
 * Flags and the fpuContext/vecContext pointers are deliberately
 * preserved - they are metadata owned by the saved context.
 */
static void copyContext(struct ExceptionContext *dst,
                        struct ExceptionContext *src)
{
    int i;

    for (i = 0; i < RISCV_REGSAVE_CNT; i++)
        dst->x[i] = src->x[i];
    dst->pc = src->pc;
    dst->sr = src->sr;
}

/*
 * D is named with a whole ISA string, not +d: on an ISA with Zcmp
 * (Hazard3) the assembler refuses +d (Zcmp excludes D's compressed
 * loads and stores), and nothing below needs compressing.
 */
#define FPU_ARCH_F      ".option push\n.option arch, +f\n"
#if __riscv_xlen == 64
#define FPU_ARCH_D      ".option push\n.option arch, rv64imafd_zicsr\n"
#elif __riscv_xlen == 32
#define FPU_ARCH_D      ".option push\n.option arch, rv32imafd_zicsr\n"
#else
#error unexpected __riscv_xlen
#endif
#define FPU_ARCH_END    ".option pop\n"

#ifndef __riscv_flen
/*
 * A build without F (a soft-float ABI) can still run on a core with F
 * registers, and programs built for it with F instructions (-march with
 * f, same ABI) use them, so their state is switched when the core has
 * them. Finding out takes machine-mode CSRs, so only M-mode builds ask
 * (any other build without F switches no FPU state).
 * 0 = no F registers, 32 = F only (fsw/flw), 64 = D (fsd/fld).
 */
static int krnFPUWidth;

int krnRVHasFPU(void)
{
    return krnFPUWidth != 0;
}

#if defined(__AROSPLATFORM_RISCV_MMODE__)
/*
 * Trap handler for krnRVTrialStore(): steps over the trapping 4-byte
 * store and returns 1 in a0. 64-byte aligned, as CLIC mode takes the
 * base from mtvec[XLEN-1:6].
 */
asm(
    ".pushsection .text\n"
    ".balign 64\n"
    "krnRVTrialTrap:\n"
    "    csrr a0, mepc\n"
    "    addi a0, a0, 4\n"
    "    csrw mepc, a0\n"
    "    li   a0, 1\n"
    "    mret\n"
    ".popsection\n"
);
extern void krnRVTrialTrap(void);

/*
 * Run one store of f0 (fsw for width 32, fsd for 64) with mtvec pointed
 * at krnRVTrialTrap and interrupts off; 1 if it ran without a trap.
 * The stores are not compressed, so the handler's mepc + 4 is right.
 * mstatus' interrupt and previous-mode bits, which a taken trap and its
 * mret change, are put back afterwards.
 */
static int krnRVTrialStore(int width)
{
    const unsigned long keep = RV_STATUS_IE | RV_STATUS_PIE | RV_STATUS_PP_KERNEL;
    unsigned long tvec = csr_read(mtvec);
    unsigned long status = csr_read(RV_CSR_STATUS);
    register unsigned long trapped asm("a0");
    UQUAD slot __attribute__((aligned(8)));
    int ran;

    csr_clear(RV_CSR_STATUS, RV_STATUS_IE);
    csr_write(mtvec, (IPTR)krnRVTrialTrap | (tvec & 0x3f));
    if (width == 64)
        asm volatile(FPU_ARCH_D ".option norvc\n"
                     "li  %0, 0\n"
                     "fsd f0, %1\n"
                     FPU_ARCH_END
                     : "=&r"(trapped), "=m"(slot));
    else
        asm volatile(FPU_ARCH_F ".option norvc\n"
                     "li  %0, 0\n"
                     "fsw f0, %1\n"
                     FPU_ARCH_END
                     : "=&r"(trapped), "=m"(slot));
    ran = (trapped == 0);
    csr_write(mtvec, tvec);
    csr_clear(RV_CSR_STATUS, keep);
    csr_set(RV_CSR_STATUS, status & keep);

    return ran;
}
#endif

/*
 * misa names F and D when it is implemented, but the privileged spec
 * lets it read 0. The probe then enables FS and keeps it only if the
 * write sticks (as riscv-all's V probe does with VS), and tries an F
 * store before a D store, since FS may be writable without F on a core
 * with S-mode. The trial runs before the kernel's exception handlers
 * are in place, so krnRVTrialStore() points mtvec at its own handler.
 */
static int krnRVProbeFPU(struct KernelBase *KernelBase)
{
#if defined(__AROSPLATFORM_RISCV_MMODE__)
    unsigned long misa = csr_read(misa);

    if (misa & (1UL << ('D' - 'A')))
        krnFPUWidth = 64;
    else if (misa & (1UL << ('F' - 'A')))
        krnFPUWidth = 32;
    else if (misa == 0)
    {
        csr_set(RV_CSR_STATUS, RV_STATUS_FS_INITIAL);
        if ((csr_read(RV_CSR_STATUS) & RV_STATUS_FS) && krnRVTrialStore(32))
            krnFPUWidth = krnRVTrialStore(64) ? 64 : 32;
        if (!krnFPUWidth)
            csr_clear(RV_CSR_STATUS, RV_STATUS_FS);

        if (krnFPUWidth == 64)
            bug("[Kernel] misa reads 0; trial found F and D\n");
        else if (krnFPUWidth == 32)
            bug("[Kernel] misa reads 0; trial found F\n");
        else
            bug("[Kernel] misa reads 0; no F found: FP state is not switched\n");
    }

    /* As a build with F enables it at startup; tasks start with FS
       Initial (preparecontext.c), which reads back 0 without F */
    if (krnFPUWidth)
        csr_set(RV_CSR_STATUS, RV_STATUS_FS_INITIAL);
#endif
    (void)KernelBase;
    return TRUE;
}

ADD2INITLIB(krnRVProbeFPU, 5);
#endif

/*
 * The FP registers are saved in 8-byte slots. An F-only core uses
 * fsw/flw, while a core with D needs fsd/fld to preserve the entire
 * register even under a single-precision calling convention.
 * fcvt.[sd].w from zero generates +0.0 on RV32 and RV64.
 * A build without F assembles both forms (.option arch) and picks one
 * by what the core has (krnFPUWidth).
 */
#if defined(__riscv_flen) && __riscv_flen == 32
#define FSX     "fsw "
#define FLX     "flw "
#define FZERO   "fcvt.s.w "
#else
#define FSX     "fsd "
#define FLX     "fld "
#define FZERO   "fcvt.d.w "
#endif

#define FPU_SAVE(FSX) \
        FSX "f0,  0(%1)  \n " FSX "f1,  8(%1)  \n " FSX "f2,  16(%1) \n" \
        FSX "f3,  24(%1) \n " FSX "f4,  32(%1) \n " FSX "f5,  40(%1) \n" \
        FSX "f6,  48(%1) \n " FSX "f7,  56(%1) \n " FSX "f8,  64(%1) \n" \
        FSX "f9,  72(%1) \n " FSX "f10, 80(%1) \n " FSX "f11, 88(%1) \n" \
        FSX "f12, 96(%1) \n " FSX "f13, 104(%1)\n " FSX "f14, 112(%1)\n" \
        FSX "f15, 120(%1)\n " FSX "f16, 128(%1)\n " FSX "f17, 136(%1)\n" \
        FSX "f18, 144(%1)\n " FSX "f19, 152(%1)\n " FSX "f20, 160(%1)\n" \
        FSX "f21, 168(%1)\n " FSX "f22, 176(%1)\n " FSX "f23, 184(%1)\n" \
        FSX "f24, 192(%1)\n " FSX "f25, 200(%1)\n " FSX "f26, 208(%1)\n" \
        FSX "f27, 216(%1)\n " FSX "f28, 224(%1)\n " FSX "f29, 232(%1)\n" \
        FSX "f30, 240(%1)\n " FSX "f31, 248(%1)\n" \
        "csrr %0, fcsr\n"

#define FPU_RESTORE(FLX) \
        "csrw fcsr, %1\n" \
        FLX "f0,  0(%0)  \n " FLX "f1,  8(%0)  \n " FLX "f2,  16(%0) \n" \
        FLX "f3,  24(%0) \n " FLX "f4,  32(%0) \n " FLX "f5,  40(%0) \n" \
        FLX "f6,  48(%0) \n " FLX "f7,  56(%0) \n " FLX "f8,  64(%0) \n" \
        FLX "f9,  72(%0) \n " FLX "f10, 80(%0) \n " FLX "f11, 88(%0) \n" \
        FLX "f12, 96(%0) \n " FLX "f13, 104(%0)\n " FLX "f14, 112(%0)\n" \
        FLX "f15, 120(%0)\n " FLX "f16, 128(%0)\n " FLX "f17, 136(%0)\n" \
        FLX "f18, 144(%0)\n " FLX "f19, 152(%0)\n " FLX "f20, 160(%0)\n" \
        FLX "f21, 168(%0)\n " FLX "f22, 176(%0)\n " FLX "f23, 184(%0)\n" \
        FLX "f24, 192(%0)\n " FLX "f25, 200(%0)\n " FLX "f26, 208(%0)\n" \
        FLX "f27, 216(%0)\n " FLX "f28, 224(%0)\n " FLX "f29, 232(%0)\n" \
        FLX "f30, 240(%0)\n " FLX "f31, 248(%0)\n"

#define FPU_ZERO(FZERO) \
        "csrw fcsr, zero\n" \
        FZERO "f0,  zero\n " FZERO "f1,  zero\n " FZERO "f2,  zero\n" \
        FZERO "f3,  zero\n " FZERO "f4,  zero\n " FZERO "f5,  zero\n" \
        FZERO "f6,  zero\n " FZERO "f7,  zero\n " FZERO "f8,  zero\n" \
        FZERO "f9,  zero\n " FZERO "f10, zero\n " FZERO "f11, zero\n" \
        FZERO "f12, zero\n " FZERO "f13, zero\n " FZERO "f14, zero\n" \
        FZERO "f15, zero\n " FZERO "f16, zero\n " FZERO "f17, zero\n" \
        FZERO "f18, zero\n " FZERO "f19, zero\n " FZERO "f20, zero\n" \
        FZERO "f21, zero\n " FZERO "f22, zero\n " FZERO "f23, zero\n" \
        FZERO "f24, zero\n " FZERO "f25, zero\n " FZERO "f26, zero\n" \
        FZERO "f27, zero\n " FZERO "f28, zero\n " FZERO "f29, zero\n" \
        FZERO "f30, zero\n " FZERO "f31, zero\n"

static void krnSaveFPU(struct FpuContext *fpu)
{
    unsigned long fcsr;

#ifdef __riscv_flen
    asm volatile(FPU_SAVE(FSX) : "=r"(fcsr) : "r"(fpu->f) : "memory");
#else
    if (krnFPUWidth == 64)
        asm volatile(FPU_ARCH_D FPU_SAVE("fsd ") FPU_ARCH_END
                     : "=r"(fcsr) : "r"(fpu->f) : "memory");
    else
        asm volatile(FPU_ARCH_F FPU_SAVE("fsw ") FPU_ARCH_END
                     : "=r"(fcsr) : "r"(fpu->f) : "memory");
#endif

    fpu->fcsr = fcsr;
}

static void krnRestoreFPU(struct FpuContext *fpu)
{
#ifdef __riscv_flen
    asm volatile(FPU_RESTORE(FLX)
                 : : "r"(fpu->f), "r"((unsigned long)fpu->fcsr) : "memory");
#else
    if (krnFPUWidth == 64)
        asm volatile(FPU_ARCH_D FPU_RESTORE("fld ") FPU_ARCH_END
                     : : "r"(fpu->f), "r"((unsigned long)fpu->fcsr) : "memory");
    else
        asm volatile(FPU_ARCH_F FPU_RESTORE("flw ") FPU_ARCH_END
                     : : "r"(fpu->f), "r"((unsigned long)fpu->fcsr) : "memory");
#endif
}

/* Load the canonical clean FPU state for a task that never used FP -
   the previous owner's registers must not leak through (see FZERO) */
static void krnInitFPU(void)
{
#ifdef __riscv_flen
    asm volatile(FPU_ZERO(FZERO));
#else
    if (krnFPUWidth == 64)
        asm volatile(FPU_ARCH_D FPU_ZERO("fcvt.d.w ") FPU_ARCH_END);
    else
        asm volatile(FPU_ARCH_F FPU_ZERO("fcvt.s.w ") FPU_ARCH_END);
#endif
}

void cpu_Switch(regs_t *regs)
{
    struct Task *task = GET_THIS_TASK;
    struct ExceptionContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;

    copyContext(ctx, regs);
    task->tc_SPReg = (APTR)regs->sp;

    /*
     * Lazy FPU switching: the task's FS state was captured into sr at
     * trap entry. Only a dirty FPU needs saving; resume Clean so the
     * next modification is tracked again.
     *
     * NOTE: this trusts that no FP code runs in the trap handler before
     * cpu_Switch() - kernel objects should eventually be built FP-free
     * to guarantee it.
     */
    if (krnRVHasFPU() && (ctx->sr & RV_STATUS_FS) == RV_STATUS_FS_DIRTY)
    {
        krnSaveFPU(ctx->fpuContext);
        ctx->Flags |= ECF_FPU;
        ctx->sr = (ctx->sr & ~RV_STATUS_FS) | RV_STATUS_FS_CLEAN;
    }

    /* TODO: save the vector state here when VS reads dirty (the
       VectorContext layout is ready, see kernel_cpu.h) */

    /*
     * Account the run segment that just ended: cycles for the usage
     * window (normalized by the platform's RVI_TimerTick), and wall
     * time for the task's cumulative CPU time.
     */
    if ((task->tc_Flags & TF_ETASK) && task->tc_UnionETask.tc_ETask &&
        __riscv_arosintern.RVI_TimebaseFreq)
    {
        struct IntETask *iet = IntETask(task->tc_UnionETask.tc_ETask);
        uint64_t freq = __riscv_arosintern.RVI_TimebaseFreq;
        uint64_t ran = krnRVReadTime() - iet->iet_private1;
        uint64_t ns;

        iet->iet_private2 += ran;

        ns = (ran / freq) * 1000000000ULL +
             ((ran % freq) * 1000000000ULL) / freq;
        iet->iet_CpuTime.tv_nsec += ns % 1000000000ULL;
        iet->iet_CpuTime.tv_sec += ns / 1000000000ULL;
        while (iet->iet_CpuTime.tv_nsec >= 1000000000)
        {
            iet->iet_CpuTime.tv_nsec -= 1000000000;
            iet->iet_CpuTime.tv_sec++;
        }
    }

    core_Switch();
}

void cpu_Dispatch(regs_t *regs)
{
    struct Task *task;

    while (!(task = core_Dispatch()))
    {
        /*
         * Nothing to run at all - the idle task should normally keep
         * this from happening, so this is only the window before it
         * exists. Sleep until a trap is pending; krnRVIdleWait() counts
         * only the wfi as this CPU's idle time, as for the idle task,
         * and returns with traps still masked. Then open them for the
         * trap to be taken.
         */
        krnRVIdleWait();
        csr_set(RV_CSR_STATUS, RV_STATUS_IE);
        csr_clear(RV_CSR_STATUS, RV_STATUS_IE);

        /* Returns with traps masked: the tick below and core_Dispatch() are next */
        core_RunSoftInts();

        if ((csr_read(RV_CSR_IP) & RV_IP_TIMER) &&
            __riscv_arosintern.RVI_TimerTick)
            __riscv_arosintern.RVI_TimerTick(NULL);
    }

    copyContext(regs, task->tc_UnionETask.tc_ETask->et_RegFrame);

    /*
     * Bring in the task's FPU state: restore it if it ever used FP,
     * otherwise present the canonical clean state (the previous
     * owner's registers must not leak through).
     */
    if (krnRVHasFPU())
    {
        struct ExceptionContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;

        if (ctx->Flags & ECF_FPU)
            krnRestoreFPU(ctx->fpuContext);
        else
            krnInitFPU();
    }

    /* The task starts running now - stamp its launch time */
    if ((task->tc_Flags & TF_ETASK) && task->tc_UnionETask.tc_ETask)
    {
        IntETask(task->tc_UnionETask.tc_ETask)->iet_private1 = krnRVReadTime();
#if defined(__AROSEXEC_SMP__)
        /* Where it runs: Signal()/SetTaskPri() aim their IPIs by this */
        IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuNumber = krnRVCPUNumber();
#endif
    }

    /* Handle task's flags */
    if (task->tc_Flags & TF_EXCEPT)
        Exception();

    if (task->tc_Flags & TF_LAUNCH)
    {
        AROS_UFC1(void, task->tc_Launch,
                  AROS_UFCA(struct ExecBase *, SysBase, A6));
    }
    /* Leave the trap and resume the new task */
}
