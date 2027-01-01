/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Hazard3's external interrupt controller (Xh3irq) for the
          rp2350-riscv target.

    The CSRs and their behaviour were written from the RP2350
    datasheet's Hazard3 chapter and the Hazard3 RTL
    (hazard3_irq_ctrl.v, hazard3_csr.v), read as documentation.

    kernel.resource's KrnAddIRQHandler()/KrnRemIRQHandler() enable and
    disable a line through ictl_enable_irq()/ictl_disable_irq() below;
    krnXh3irqDispatch() is riscv-native's RVI_ExternalIRQ hook, which
    runs the handlers of every line the controller has pending. Every
    line stays at priority 0 and the hook runs with interrupts masked:
    one line never preempts another.
*/

#include <inttypes.h>
#include <exec/types.h>
#include <asm/cpu.h>

#include "kernel_intern.h"

#include <kernel_base.h>
#include <kernel_globals.h>
#include <kernel_interrupts.h>

/* Deliveries per line, and dispatch hook calls */
volatile ULONG __rp2350_irq_counts[RP2350_IRQ_COUNT];
volatile ULONG __rp2350_irq_traps;
/* Lines throttled for storming, since boot */
volatile ULONG __rp2350_irq_throttles;

/*
 * A line served more than this many times in one hook call is
 * storming: it is throttled, never masked for good, as on riscv64-sbi
 * (a busy level line looks like a stuck one). The count is per line,
 * not a run of one line in a row: with every line at priority 0 the
 * controller serves the lowest pending line first, so a lower line
 * that keeps coming back would otherwise reset the run of a stuck one
 * and keep this hook from returning.
 */
#define IRQ_STORM_RUN   65536

/*
 * A throttled line stays off for at least one tick period of mtime.
 * A run of IRQ_STORM_RUN takes longer than a tick here, so the tick is
 * already due when the hook returns: enabling the line at that tick
 * would start the next run before the interrupted code got to run at
 * all.
 */
#define IRQ_THROTTLE_US (MMODE_TIMEBASE_HZ / RP2350_TICK_HZ)

/*
 * Lines throttled and still wanted, one bit each, and the low word of
 * mtime when each was throttled: the tick enables them again
 * (krnRP2350TimerTick()). ictl_disable_irq() takes a line's mark off,
 * so a line whose last handler has gone stays off. Changed only with
 * interrupts masked (the hook, the tick, and the ictl calls, which
 * kernel.resource makes under Disable()).
 */
static ULONG irqThrottled[(RP2350_IRQ_COUNT + 31) / 32];
static ULONG irqThrottledAt[RP2350_IRQ_COUNT];

/*
 * Serves per line in the current hook call: irqServedIn holds the
 * hook call (__rp2350_irq_traps) its count belongs to, so no array is
 * cleared on entry.
 */
static ULONG irqServed[RP2350_IRQ_COUNT];
static ULONG irqServedIn[RP2350_IRQ_COUNT];

/*
 * Every line disabled, nothing forced, every priority 0, and the
 * priority stack idle: written rather than left to their reset values,
 * since a debugger can load and start an image without a core reset.
 */
void krnXh3irqInit(void)
{
    unsigned long w;

    for (w = 0; w < (RP2350_IRQ_COUNT + 15) / 16; w++)
    {
        csr_write(RP2350_CSR_MEIEA, w);
        csr_write(RP2350_CSR_MEIFA, w);
    }
    for (w = 0; w < (RP2350_IRQ_COUNT + 3) / 4; w++)
        csr_write(RP2350_CSR_MEIPRA, w);
    csr_write(RP2350_CSR_MEICONTEXT, RP2350_MEICONTEXT_IDLE);
}

/* kernel.resource's interrupt controller calls (kernel_arch.h) */
void ictl_enable_irq(irqid_t irq, struct KernelBase *KernelBase)
{
    (void)KernelBase;

    if (irq < RP2350_IRQ_COUNT)
        csr_set(RP2350_CSR_MEIEA, RP2350_IRQ_WINDOW_BIT(irq));
}

void ictl_disable_irq(irqid_t irq, struct KernelBase *KernelBase)
{
    (void)KernelBase;

    if (irq < RP2350_IRQ_COUNT)
    {
        csr_clear(RP2350_CSR_MEIEA, RP2350_IRQ_WINDOW_BIT(irq));
        irqThrottled[irq / 32] &= ~(1UL << (irq % 32));
    }
}

/*
 * RVI_TimerTick: the machine-mode tick, then every line throttled for
 * at least IRQ_THROTTLE_US enabled again.
 */
void krnRP2350TimerTick(struct ExceptionContext *ctx)
{
    unsigned int i, b;
    ULONG now;

    krnTimerTick(ctx);

    now = (ULONG)krnMTimeRead();
    for (i = 0; i < sizeof(irqThrottled) / sizeof(irqThrottled[0]); i++)
    {
        if (!irqThrottled[i])
            continue;
        for (b = 0; b < 32; b++)
        {
            irqid_t irq = i * 32 + b;

            if ((irqThrottled[i] & (1UL << b)) &&
                now - irqThrottledAt[irq] >= IRQ_THROTTLE_US)
            {
                irqThrottled[i] &= ~(1UL << b);
                csr_set(RP2350_CSR_MEIEA, RP2350_IRQ_WINDOW_BIT(irq));
            }
        }
    }
}

/*
 * RVI_ExternalIRQ: serve lines until meinext says none is pending. A
 * read of meinext that returns a line also clears that line's force
 * bit; a device's line clears when its handler has quietened it. With
 * no preemption in use, meinext is read without its update bit.
 *
 * On every external interrupt trap the controller saves its priority
 * stack in meicontext and raises the current priority above that of
 * the line taken; mret restores it only while meicontext.mreteirq is
 * still set, and any other trap taken in between clears that bit. The
 * kernel does take one: after this hook, the outermost trap runs the
 * pending soft interrupts with interrupts enabled
 * (core_ExitInterrupt()), so a tick can arrive there, inside this
 * trap. The restore would then be lost and every priority 0 line
 * masked for good. So the hook leaves the stack idle itself before it
 * returns: with mreteirq clear, mret restores nothing, and the current
 * priority is already 0.
 *
 * A line served more than IRQ_STORM_RUN times in one call is disabled
 * and marked, and the loop goes on with the others; the first tick at
 * least IRQ_THROTTLE_US later enables it again.
 *
 * It prints nothing on the normal path, and otherwise writes straight
 * to the console (krnUartPutStr()).
 */
void krnXh3irqDispatch(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    unsigned long next;
    __rp2350_irq_traps++;

    while (!((next = csr_read(RP2350_CSR_MEINEXT)) & RP2350_MEINEXT_NOIRQ))
    {
        irqid_t irq = RP2350_MEINEXT_IRQ(next);

        if (irq >= RP2350_IRQ_COUNT || !KernelBase)
        {
            /* No such line is ever enabled: not expected */
            krnUartPutStr("[irq] line ");
            krnUartPutDec(irq);
            krnUartPutStr(" pending with no handler table - disabled\n");
            csr_clear(RP2350_CSR_MEIEA, RP2350_IRQ_WINDOW_BIT(irq));
            continue;
        }
        __rp2350_irq_counts[irq]++;
        krnRunIRQHandlers(KernelBase, irq);

        if (irqServedIn[irq] != __rp2350_irq_traps)
        {
            irqServedIn[irq] = __rp2350_irq_traps;
            irqServed[irq] = 0;
        }
        if (++irqServed[irq] > IRQ_STORM_RUN)
        {
            csr_clear(RP2350_CSR_MEIEA, RP2350_IRQ_WINDOW_BIT(irq));
            irqThrottled[irq / 32] |= 1UL << (irq % 32);
            irqThrottledAt[irq] = (ULONG)krnMTimeRead();
            __rp2350_irq_throttles++;
            irqServed[irq] = 0;
            krnUartPutStr("[irq] line ");
            krnUartPutDec(irq);
            krnUartPutStr(" storming - throttled for a tick\n");
        }
    }

    csr_write(RP2350_CSR_MEICONTEXT, RP2350_MEICONTEXT_IDLE);
}
