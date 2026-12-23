/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GIC-400 (GICv2) driver: dispatch, per-core setup, SGI IPIs and
    the routing of shared interrupts. SGIs are IRQs here: group 0 is
    secure-only, and Disable() masks I and F alike anyway.
*/

#include <aros/kernel.h>

#include "kernel_base.h"

#include <proto/kernel.h>
#include <proto/exec.h>

#include <inttypes.h>

#include "kernel_intern.h"
#include "kernel_debug.h"
#include "kernel_cpu.h"
#include "kernel_interrupts.h"
#include "tls.h"
#include "io.h"

#include "exec_platform.h"

#include "gic400.h"
#include "gentimer.h"

#define GICD(o)     (*(volatile uint32_t *)(gic_dist + (o)))
#define GICC(o)     (*(volatile uint32_t *)(gic_cpuif + (o)))

#define GICD_CTLR       0x000
#define GICD_ISENABLER  0x100
#define GICD_ICENABLER  0x180
#define GICD_ISPENDR    0x200
#define GICD_IPRIORITYR 0x400
#define GICD_ITARGETSR  0x800
#define GICD_ICFGR      0xC00
#define GICD_SGIR       0xF00

/* INTIDs below this are private to a core (SGIs and PPIs); at and above
   it they are shared and need explicit routing and trigger configuration. */
#define GIC400_FIRST_SPI    32
/* INTIDs below this are SGIs (IPIs) */
#define GIC400_FIRST_PPI    16

#define GICC_CTLR   0x000
#define GICC_PMR    0x004
#define GICC_IAR    0x00C
#define GICC_EOIR   0x010

#define GIC400_SPURIOUS 1023

#define GIC400_MAXCPUS  8

static uintptr_t gic_dist;
static uintptr_t gic_cpuif;

/* Each core's CPU interface bit, as its banked ITARGETSR0 reads */
static uint8_t gic_cpu_if[GIC400_MAXCPUS];

/* A core that has not reported yet is assumed to be its logical number */
static inline uint8_t gic_cpu_mask(int cpu)
{
    return gic_cpu_if[cpu] ? gic_cpu_if[cpu] : (1u << cpu);
}

void gic400_setbase(uintptr_t dist, uintptr_t cpuif)
{
    gic_dist = dist;
    gic_cpuif = cpuif;
}

#if defined(__AROSEXEC_SMP__)
extern void handle_ipi(uint32_t, uint32_t);

/* SGIs carry no payload: one slot per (target, source) so two senders
 * can't clobber each other's data word. */
struct gic_ipislot
{
    volatile uint32_t   is_Msg;
    volatile uint32_t   is_Data;
};

static struct gic_ipislot gic_ipi_slot[GIC400_MAXCPUS][GIC400_MAXCPUS];
#endif

/* PMR, GICC_CTLR and the first ISENABLER are banked per core */
void gic400_init_core(void)
{
    GICC(GICC_PMR) = 0xF0;
    GICC(GICC_CTLR) = 1;

#if defined(__AROSEXEC_SMP__)
    int cpu = GetCPUNumber();

    /* Logical numbers follow the device tree, not the GIC */
    if (cpu < GIC400_MAXCPUS)
        gic_cpu_if[cpu] = *(volatile uint8_t *)(gic_dist + GICD_ITARGETSR);

    *((volatile uint8_t *)(gic_dist + GICD_IPRIORITYR + GIC400_IPI_SGI)) = 0xA0;
    GICD(GICD_ISENABLER) = 1u << GIC400_IPI_SGI;
#endif
}

/* ARMI_InitCore for a GIC platform */
void gic400_init_cpu(APTR _kernelBase, APTR _sysBase)
{
    /* Per-CPU TLS; PrepareExecBase only sets the boot core's */
    SCHEDQUANTUM_SET(SCHEDQUANTUM_VALUE);
    SCHEDELAPSED_SET(SCHEDQUANTUM_VALUE);

    gic400_init_core();
}

void gic400_irq_init(void)
{
    /* Distributor + CPU interface: mask everything, then enable, PMR open. */
    GICD(GICD_CTLR) = 0;
    GICC(GICC_CTLR) = 0;
    GICC(GICC_PMR) = 0xF0;
    GICD(GICD_CTLR) = 1;
    GICC(GICC_CTLR) = 1;
}

void gic400_irq_enable_trigger(int irq, int edge)
{
    *((volatile uint8_t *)(gic_dist + GICD_IPRIORITYR + irq)) = 0xA0;

    if (irq >= GIC400_FIRST_SPI)
    {
        /* A shared interrupt reaches no core until it is targeted at one */
        uint32_t cfg;

        gic400_irq_route(irq);

        /*
         * The only read-modify-write of a register shared between
         * interrupts. Every caller with a shared interrupt comes through
         * KrnAddIRQHandler(), which holds kb_IntrSpinLock in write mode;
         * the per-core timer passes a PPI and does not get here. The
         * priority and target registers are byte accessible and written
         * whole, the enable registers are write-one. The same lock keeps
         * the target written above from changing under the enable
         * (KrnModifyIRQA()).
         */
        cfg = GICD(GICD_ICFGR + 4 * (irq / 16));
        if (edge)
            cfg |= (2u << ((irq % 16) * 2));
        else
            cfg &= ~(2u << ((irq % 16) * 2));
        GICD(GICD_ICFGR + 4 * (irq / 16)) = cfg;
    }

    GICD(GICD_ISENABLER + 4 * (irq / 32)) = 1u << (irq % 32);
}

/* Peripheral lines are level triggered unless a platform says otherwise */
void gic400_irq_enable(int irq)
{
    gic400_irq_enable_trigger(irq, 0);
}

void gic400_irq_disable(int irq)
{
    GICD(GICD_ICENABLER + 4 * (irq / 32)) = 1u << (irq % 32);
}

/*
 * The core each shared interrupt is delivered to; 0, the boot core, until
 * something asks for another. Kept here and not read back from the
 * distributor, whose target registers hold whatever the firmware left.
 *
 * Written under kb_IntrSpinLock in write mode, which is also what
 * KrnAddIRQHandler() holds around the enable: a new target is either
 * seen by the enable or written after it, never lost between the two.
 */
static uint8_t gic_irq_cpu[IRQ_COUNT];

#define GICD_TARGET(irq) \
    (*(volatile uint8_t *)(gic_dist + GICD_ITARGETSR + (irq)))

/*
 * Point a shared interrupt at its core. The target registers hold a byte
 * for each interrupt and that byte is written whole, so interrupts next
 * to this one are not touched.
 */
void gic400_irq_route(int irq)
{
    if ((irq >= GIC400_FIRST_SPI) && (irq < IRQ_COUNT))
        GICD_TARGET(irq) = gic_cpu_mask(gic_irq_cpu[irq]);
}

/*
 * Deliver a shared interrupt to another core. Returns 0 if it can not be:
 * a private interrupt (SGI, PPI) belongs to every core by nature, and the
 * distributor ignores the write for an interrupt or a core it does not
 * have, or one this (non-secure) side may not change.
 *
 * Nothing is masked for the change. An interrupt that is pending moves to
 * the new core with the write. One that a core has acknowledged stays
 * active on that core and is ended there, by the same pass of the dispatch
 * loop that read it. That does not keep it from the new core: its line is
 * still up until a handler has seen to the device, and the distributor
 * signals it to the new core at once (active is counted for each core in
 * QEMU, and a GIC-400 may do the same for one that is active and pending).
 * gic400_run_irq() is what keeps the handlers on one core.
 */
int gic400_irq_settarget(int irq, int cpu)
{
    uint8_t target;

    if ((irq < GIC400_FIRST_SPI) || (irq >= IRQ_COUNT))
        return 0;
    if ((cpu < 0) || (cpu >= GIC400_MAXCPUS))
        return 0;

    target = gic_cpu_mask(cpu);

    GICD_TARGET(irq) = target;
    if (GICD_TARGET(irq) != target)
    {
        /* Not taken: leave it where it was */
        GICD_TARGET(irq) = gic_cpu_mask(gic_irq_cpu[irq]);
        return 0;
    }

    gic_irq_cpu[irq] = cpu;

    return 1;
}

/* The core a shared interrupt is delivered to; -1 for a private one */
int gic400_irq_gettarget(int irq)
{
    if ((irq < GIC400_FIRST_SPI) || (irq >= IRQ_COUNT))
        return -1;

    return gic_irq_cpu[irq];
}

/*
 * Run the handlers of an interrupt this core has acknowledged, if the
 * interrupt is this core's.
 *
 * A shared interrupt can be given to another core between the acknowledge
 * and here: KrnModifyIRQA() only waits for the cores that are inside
 * krnRunIRQHandlers(). The new core is then signalled the same interrupt
 * and both would run its handlers, at the same time. So the core is
 * compared with the target under kb_IntrSpinLock in read mode, which
 * KrnModifyIRQA() takes in write mode to change the target: the target
 * stays what it is while any core runs handlers, only the core it names
 * runs them, and that makes it one core at a time. krnRunIRQHandlers()
 * takes the lock in read mode again, which a reader may do: a writer that
 * waits does not hold readers off.
 *
 * The core that finds the interrupt gone ends it. A level triggered line
 * stays up, so the core it was given to takes it. An edge (an MSI) would
 * be lost, so it is set pending again, for the new target.
 */
void gic400_run_irq(struct KernelBase *KernelBase, int irq)
{
#if defined(__AROSEXEC_SMP__)
    KrnSpinLock(&KernelBase->kb_IntrSpinLock, NULL, SPINLOCK_MODE_READ);
    if ((irq < GIC400_FIRST_SPI) || (irq >= IRQ_COUNT) ||
        (gic_irq_cpu[irq] == GetCPUNumber()))
    {
        krnRunIRQHandlers(KernelBase, irq);
    }
    else if (GICD(GICD_ICFGR + 4 * (irq / 16)) & (2u << ((irq % 16) * 2)))
    {
        GICD(GICD_ISPENDR + 4 * (irq / 32)) = 1u << (irq % 32);
    }
    KrnSpinUnLock(&KernelBase->kb_IntrSpinLock);
#else
    krnRunIRQHandlers(KernelBase, irq);
#endif
}

void gic400_send_ipi(uint32_t ipi, uint32_t ipi_data, uint32_t cpumask)
{
#if defined(__AROSEXEC_SMP__)
    int src = GetCPUNumber();
    uint32_t targets = 0;
    int cpu;

    /* Disable() keeps a Signal from re-entering. */
    Disable();

    for (cpu = 0; cpu < GIC400_MAXCPUS; cpu++)
    {
        if (!(cpumask & (1 << cpu)))
            continue;

        gic_ipi_slot[cpu][src].is_Data = ipi_data;
        __atomic_fetch_or(&gic_ipi_slot[cpu][src].is_Msg, ipi, __ATOMIC_RELEASE);
        targets |= gic_cpu_mask(cpu);
    }

    /* Order the Normal-memory slots before the Device SGIR write */
    dsb();

    /* Bits 23:16 are the CPU target list */
    GICD(GICD_SGIR) = (targets << 16) | GIC400_IPI_SGI;

    Enable();
#else
    (void)ipi; (void)ipi_data; (void)cpumask;
#endif
}

void gic400_handle_ipi(void)
{
#if defined(__AROSEXEC_SMP__)
    int cpu = GetCPUNumber();
    int src;

    for (src = 0; src < GIC400_MAXCPUS; src++)
    {
        /* Bits set after the exchange arrive with a fresh SGI */
        uint32_t msg = __atomic_exchange_n(&gic_ipi_slot[cpu][src].is_Msg, 0,
                                           __ATOMIC_ACQUIRE);

        if (msg)
            handle_ipi(msg, gic_ipi_slot[cpu][src].is_Data);
    }
#endif
}

/*
 * A source that is never acknowledged is re-presented as a fresh exception
 * rather than looping inside one dispatch, so the run length has to be
 * tracked across calls to be seen at all.
 *
 * It is tracked on the core that takes the interrupt. A shared interrupt
 * is taken where it is targeted, so its run shows on that core, and two
 * cores do not reset or tear each other's count. No source is recorded
 * as INTID 0: that is an SGI, which is never counted.
 */
struct irq_storm
{
    uint32_t        last;
    unsigned int    repeats;
    uint64_t        since;
};

#if defined(__AROSEXEC_SMP__)
static struct irq_storm irq_storm[AARCH64_MAXCPUS];
#define IRQ_STORM()     (&irq_storm[GetCPUNumber()])
#else
static struct irq_storm irq_storm[1];
#define IRQ_STORM()     (&irq_storm[0])
#endif

void gic400_irq_process(void)
{
    for (;;)
    {
        uint32_t iar = GICC(GICC_IAR);
        uint32_t intid = iar & 0x3FF;
        uint64_t now, freq;
        struct irq_storm *storm;

        if (intid >= GIC400_SPURIOUS)
            break;

        /* SGIs and the tick bypass krnRunIRQHandlers: the global
         * KernelBase is still NULL while the secondaries already tick. */
        if (intid < GIC400_FIRST_PPI)
            gic400_handle_ipi();
        else if (intid == GENTIMER_PPI)
            gentimer_tick();
        else if (KernelBase)
            gic400_run_irq(KernelBase, intid);

        GICC(GICC_EOIR) = iar;

        /* SGIs end with the EOI and the tick repeats by design */
        if (intid < GIC400_FIRST_PPI || intid == GENTIMER_PPI)
            continue;

        /*
         * A level-triggered source that nobody acknowledges would be
         * re-presented forever and wedge the machine. Mask it once it has
         * proved it is not being cleared. Any other counted interrupt in
         * between clears the count.
         */
        asm volatile("mrs %0, cntpct_el0" : "=r"(now));
        asm volatile("mrs %0, cntfrq_el0" : "=r"(freq));

        storm = IRQ_STORM();

        /* Only a burst within 250ms counts, not a merely busy source */
        if ((intid != storm->last) || (now - storm->since > freq / 4))
        {
            storm->last = intid;
            storm->repeats = 0;
            storm->since = now;
        }
        else if (++storm->repeats > 10000)
        {
            gic400_irq_disable(intid);
            bug("[Kernel] IRQ %u not cleared by its handler, masked\n", intid);
            storm->repeats = 0;
            break;
        }
    }
}
