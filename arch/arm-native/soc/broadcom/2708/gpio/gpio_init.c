/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <aros/macros.h>
#include <aros/symbolsets.h>
#include <aros/libcall.h>
#include <proto/kernel.h>
#include <proto/exec.h>
#include <proto/gpio.h>

#include "gpio_private.h"
#include "rp1.h"

APTR KernelBase __attribute__((used)) = NULL;

#if defined(__AROSEXEC_SMP__)
#define INT_LOCK(b)     KrnSpinLock(&(b)->gpio_IntLock, NULL, SPINLOCK_MODE_WRITE)
#define INT_UNLOCK(b)   KrnSpinUnLock(&(b)->gpio_IntLock)
#define SOC_LOCK(b)     KrnSpinLock(&(b)->gpio_SocLock, NULL, SPINLOCK_MODE_WRITE)
#define SOC_UNLOCK(b)   KrnSpinUnLock(&(b)->gpio_SocLock)
#else
#define INT_LOCK(b)
#define INT_UNLOCK(b)
#define SOC_LOCK(b)
#define SOC_UNLOCK(b)
#endif

static inline ULONG rd(IPTR reg)
{
    return AROS_LE2LONG(*(volatile ULONG *)reg);
}

static inline void wr(IPTR reg, ULONG val)
{
    *(volatile ULONG *)reg = AROS_LONG2LE(val);
}

/* RP1's window; rp1.resource starts after us, so it is looked up on first use */
static IPTR rp1_window(struct GPIOBase *GPIOBase)
{
    IPTR bar1 = __atomic_load_n(&GPIOBase->gpio_rp1_bar1, __ATOMIC_ACQUIRE);

    if (GPIOBase->gpio_is2712 && !bar1)
    {
        struct RP1Base *rp1 = OpenResource("rp1.resource");

        if (rp1 && rp1->rp1_Present)
        {
            /* Published after the INTID: a CPU that sees the window sees it too */
            GPIOBase->gpio_rp1_irq = rp1->rp1_GPIOIrq0;
            bar1 = rp1->rp1_BAR1;
            __atomic_store_n(&GPIOBase->gpio_rp1_bar1, bar1, __ATOMIC_RELEASE);
            D(bug("[GPIO] RP1 window 0x%p, bank 0 INTID %u\n",
                  (APTR)bar1, (unsigned)GPIOBase->gpio_rp1_irq));
        }
    }
    return bar1;
}

/* Busy-wait on the 1 MHz system timer */
static void gpio_udelay(struct GPIOBase *GPIOBase, ULONG us)
{
    ULONG start = rd(SYSTIMER_CLO);

    while (rd(SYSTIMER_CLO) - start <= us)
        ;
}

static int gpio_init(struct GPIOBase *GPIOBase)
{
    int retval = FALSE;

    D(bug("[GPIO] %s()\n", __PRETTY_FUNCTION__));

    KernelBase = OpenResource("kernel.resource");

    if ((GPIOBase->gpio_periiobase = KrnGetSystemAttr(KATTR_PeripheralBase)) != 0)
    {
        InitSemaphore(&GPIOBase->gpio_Sem);
#if defined(__AROSEXEC_SMP__)
        KrnSpinInit(&GPIOBase->gpio_IntLock);
        KrnSpinInit(&GPIOBase->gpio_SocLock);
#endif
        GPIOBase->gpio_is2712 = (GPIOBase->gpio_periiobase == BCM2712_PERIIOBASE);

        D(bug("[GPIO] %s: Initialised Semaphore @ 0x%p\n", __PRETTY_FUNCTION__, &GPIOBase->gpio_Sem));

        retval = TRUE;
    }
    return retval;
}

/*****************************************************************************

    NAME */
        AROS_LH2(void, GPIOSet,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),
                        AROS_LHA( unsigned int, val, D1),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 1, Gpio)
/*  FUNCTION
        Write the output latch for a GPIO pin.

    INPUTS
        pin - GPIO controller number, not a connector pin number. The
              legacy controller path accepts 0 through 53, RP1 0 through 27.
        val - Zero requests low; any nonzero value requests high.

    RESULT
        None. A pin out of range is ignored. No hardware or range error is
        reported, and the requested level is not read back.

    NOTES
        Open gpio.resource before calling. The caller must coordinate use
        of the pin with other drivers; this resource does not reserve pins.
        Changing the latch does not select output mode or configure pulls.
        The resulting electrical level also depends on the pin's function
        and attached hardware.

        Call from task context where waiting is permitted. The write is
        protected by the resource semaphore; a sequence of GPIO calls is
        not one atomic operation. There is no pulse-width or timing guarantee.

    SEE ALSO
        GPIOSetFunc(), GPIOGet(), GPIOSetPull()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    IPTR reg;
    unsigned int bit;

    D(bug("[GPIO] %s(#%d,%d)\n", __PRETTY_FUNCTION__, pin, val));

    if (GPIOBase->gpio_is2712)
    {
        IPTR rp1 = rp1_window(GPIOBase);

        /* the set/clear aliases make this atomic */
        if (rp1 && pin < GPIO_INT_PINS)
            wr(rp1 + RP1_SYS_RIO0 + (val ? RP1_ALIAS_SET : RP1_ALIAS_CLR) + RP1_RIO_OUT, 1 << pin);
    }
    else if (pin <= 53)
    {
        reg = val? GPSET0: GPCLR0;
        reg += (pin >> 5) << 2; /* (pin / 32) << 2 */

        bit = 1 << (pin & 0x1F);

        ObtainSemaphore(&GPIOBase->gpio_Sem);

        *(volatile unsigned int *)reg = AROS_LONG2LE(bit);

        ReleaseSemaphore(&GPIOBase->gpio_Sem);
    }

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH2(void, GPIOSetFunc,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),
                        AROS_LHA( unsigned int, func, D1),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 2, Gpio)
/*  FUNCTION
        Select the hardware function assigned to a GPIO pin.

    INPUTS
        pin - GPIO controller number from 0 through 53 on the legacy path,
              0 through 27 on RP1.
        func - Legacy function code: 0 input, 1 output, 4 ALT0, 5 ALT1,
               6 ALT2, 7 ALT3, 3 ALT4 or 2 ALT5. Only the low three bits
               are used. Select an alternate function valid for this pin.
               On RP1, ALTn selects RP1 function n; ALT5 is RP1's own GPIO
               function, so it keeps the current direction.

    RESULT
        None. A pin out of range is ignored. Unsupported function/pin
        combinations are not detected or reported.

    NOTES
        Open gpio.resource before calling. Function selection changes
        hardware routing and may disconnect a peripheral already using
        the pin. The caller must own or otherwise coordinate that pin;
        there is no resource-level pin allocation.

        The legacy path preserves the other pins in the shared function
        register by a semaphore-protected read-modify-write. It does not
        change the output latch or pull configuration. Call from task
        context where waiting is permitted. Direct register writers must
        be coordinated separately.

    BUGS
        RP1 functions 6 to 8 cannot be selected with a legacy code.

    SEE ALSO
        GPIOSet(), GPIOGet(), GPIOSetPull()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    IPTR reg;

    D(bug("[GPIO] %s(#%d,%d)\n", __PRETTY_FUNCTION__, pin, func));

    if (GPIOBase->gpio_is2712)
    {
        /* RP1 function for each legacy code; input and output are RIO */
        static const UBYTE rp1_fsel[8] = { RP1_FSEL_RIO, RP1_FSEL_RIO, 5, 4, 0, 1, 2, 3 };
        IPTR rp1 = rp1_window(GPIOBase);

        if (rp1 && pin < GPIO_INT_PINS)
        {
            IPTR ctrl = rp1 + RP1_IO_BANK0 + RP1_GPIO_CTRL(pin);
            IPTR pad = rp1 + RP1_PADS_BANK0 + pin * 4;
            IPTR oe = rp1 + RP1_SYS_RIO0 + RP1_RIO_OE;

            func &= 7;

            ObtainSemaphore(&GPIOBase->gpio_Sem);

            if (func == 1)
                wr(oe + RP1_ALIAS_SET, 1 << pin);
            else if (func == 0)
                wr(oe + RP1_ALIAS_CLR, 1 << pin);

            wr(pad, (rd(pad) & ~RP1_PAD_OUT_DIS) | RP1_PAD_IN_EN);
            wr(ctrl, (rd(ctrl) & ~(RP1_CTRL_FUNCSEL_MASK | RP1_CTRL_OVER_MASK)) | rp1_fsel[func]);

            ReleaseSemaphore(&GPIOBase->gpio_Sem);
        }
    }
    else if (pin <= 53)
    {
        unsigned int val;

        reg = GPFSEL0;
        while (pin >= 10) {
            pin -= 10;
            reg += 4;
        }

        pin += (pin << 1);

        ObtainSemaphore(&GPIOBase->gpio_Sem);

        /*
         * Read-modify-write: one GPFSEL selects the function of ten pins,
         * three bits each, so a plain store of this pin's field sets the
         * other nine to input.
         */
        val = AROS_LE2LONG(*(volatile unsigned int *)reg);
        val &= ~(7 << pin);
        val |= (func & 7) << pin;
        *(volatile unsigned int *)reg = AROS_LONG2LE(val);

        ReleaseSemaphore(&GPIOBase->gpio_Sem);
    }

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH1(unsigned int, GPIOGet,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 3, Gpio)
/*  FUNCTION
        Read the sampled level of a GPIO pin on the legacy controller.

    INPUTS
        pin - GPIO controller number from 0 through 53 (0 through 27 on
              RP1), not a connector pin number.

    RESULT
        1 for a high sampled level or 0 for a low sampled level. A pin
        out of range, or a missing controller, also returns 0; the result
        does not distinguish an invalid request from a low level.

    NOTES
        Open gpio.resource before calling. The call does not select a
        function, reserve the pin, change its latch or configure its pulls.
        It performs a single register read without acquiring the resource
        semaphore. Concurrent function changes are not excluded. The value
        is a sample, not an edge count, debounced state or future guarantee.

        Safe to call from a GPIOAddIntHandler() handler.

    SEE ALSO
        GPIOSet(), GPIOSetFunc(), GPIOSetPull()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    unsigned int val = 0;

    D(bug("[GPIO] %s(#%d)\n", __PRETTY_FUNCTION__, pin));

    if (GPIOBase->gpio_is2712)
    {
        IPTR rp1 = rp1_window(GPIOBase);

        if (rp1 && pin < GPIO_INT_PINS)
            val = (rd(rp1 + RP1_SYS_RIO0 + RP1_RIO_IN) >> pin) & 1;
    }
    else if (pin <= 53)
    {
        IPTR reg = GPLEV0 + ((pin >> 5) << 2);
        unsigned int reg_val = AROS_LE2LONG(*(volatile unsigned int *)reg);
        val = (reg_val >> (pin & 0x1F)) & 1;
    }

    return val;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH2(void, GPIOSetPull,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),
                        AROS_LHA( unsigned int, pull, D1),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 4, Gpio)
/*  FUNCTION
        Configure the internal pull resistor of a GPIO pin.

    INPUTS
        pin - GPIO controller number from 0 through 53 (0 through 27 on RP1).
        pull - 0 disables both pulls, 1 selects pull-up, and 2 selects
               pull-down. Other values also disable both pulls.

    RESULT
        None. A pin out of range is ignored. The function does not report
        unsupported hardware or verify the resulting pin level.

    NOTES
        Open gpio.resource before calling. Coordinate pin ownership with
        other drivers. Pull selection does not change the output latch or
        function. On BCM2711, the function updates the selected two-bit
        field while preserving other pins in the same register. On
        BCM2835-class controllers it runs the GPPUD/GPPUDCLK sequence,
        which busy-waits a few microseconds.

        Call from task context where waiting is permitted. The register
        sequence is protected by the resource semaphore.

        BCM2835-class pull settings cannot be read back.

    SEE ALSO
        GPIOSetFunc(), GPIOSet(), GPIOGet()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    D(bug("[GPIO] %s(#%d,%d)\n", __PRETTY_FUNCTION__, pin, pull));

    if (GPIOBase->gpio_is2712)
    {
        IPTR rp1 = rp1_window(GPIOBase);

        if (rp1 && pin < GPIO_INT_PINS)
        {
            IPTR pad = rp1 + RP1_PADS_BANK0 + pin * 4;
            ULONG val;

            ObtainSemaphore(&GPIOBase->gpio_Sem);
            val = rd(pad) & ~RP1_PAD_PULL_MASK;
            if (pull == 1)
                val |= RP1_PAD_PULL_UP;
            else if (pull == 2)
                val |= RP1_PAD_PULL_DOWN;
            wr(pad, val);
            ReleaseSemaphore(&GPIOBase->gpio_Sem);
        }
    }
    else if (pin <= 53 && GPIOBase->gpio_periiobase != BCM2711_PERIIOBASE)
    {
        /* BCM2835: GPPUD 1 = down, 2 = up, clocked into the pin by GPPUDCLK */
        IPTR clk = GPPUDCLK0 + ((pin >> 5) << 2);
        ULONG ctl = (pull == 1) ? 2 : ((pull == 2) ? 1 : 0);

        ObtainSemaphore(&GPIOBase->gpio_Sem);
        wr(GPPUD, ctl);
        gpio_udelay(GPIOBase, 2);       /* >= 150 core cycles */
        wr(clk, 1 << (pin & 0x1F));
        gpio_udelay(GPIOBase, 2);
        wr(GPPUD, 0);
        wr(clk, 0);
        ReleaseSemaphore(&GPIOBase->gpio_Sem);
    }
    else if (pin <= 53)
    {
        /* BCM2711 pull configuration */
        IPTR gppup_reg = GPIO_BASE + 0xE4 + ((pin >> 4) << 2); /* GPPUPPDN0..3 on BCM2711 */
        unsigned int shift = (pin & 0x0F) << 1;
        unsigned int pull_val = (pull == 1) ? 1 : ((pull == 2) ? 2 : 0);

        ObtainSemaphore(&GPIOBase->gpio_Sem);
        unsigned int cur = AROS_LE2LONG(*(volatile unsigned int *)gppup_reg);
        cur &= ~(3 << shift);
        cur |= (pull_val << shift);
        *(volatile unsigned int *)gppup_reg = AROS_LONG2LE(cur);
        ReleaseSemaphore(&GPIOBase->gpio_Sem);
    }

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH1(unsigned int, GPIOGetFunc,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 5, Gpio)
/*  FUNCTION
        Read the hardware function selected for a GPIO pin.

    INPUTS
        pin - GPIO controller number from 0 through 53 on the legacy path,
              0 through 27 on RP1.

    RESULT
        The function code as GPIOSetFunc() takes it: 0 input, 1 output,
        4 ALT0, 5 ALT1, 6 ALT2, 7 ALT3, 3 ALT4 or 2 ALT5. A pin out of
        range, or a missing controller, returns 0, the same as an input.
        On RP1, GPIO reads as 0 or 1 by direction, never as ALT5.

    NOTES
        Open gpio.resource before calling. The call is a single register
        read without the resource semaphore, so a concurrent GPIOSetFunc()
        is not excluded.

    BUGS
        RP1 functions 6 to 8 and "none" also read as 0.

    SEE ALSO
        GPIOSetFunc()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    unsigned int val = 0;

    D(bug("[GPIO] %s(#%d)\n", __PRETTY_FUNCTION__, pin));

    if (GPIOBase->gpio_is2712)
    {
        static const UBYTE legacy[5] = { 4, 5, 6, 7, 3 };
        IPTR rp1 = rp1_window(GPIOBase);

        if (rp1 && pin < GPIO_INT_PINS)
        {
            ULONG fsel = rd(rp1 + RP1_IO_BANK0 + RP1_GPIO_CTRL(pin)) & RP1_CTRL_FUNCSEL_MASK;

            if (fsel == RP1_FSEL_RIO)
                val = (rd(rp1 + RP1_SYS_RIO0 + RP1_RIO_OE) >> pin) & 1;
            else if (fsel < 5)
                val = legacy[fsel];
        }
    }
    else if (pin <= 53)
    {
        /* ten pins to a GPFSEL, three bits each */
        IPTR reg = GPFSEL0 + ((pin / 10) << 2);

        val = (AROS_LE2LONG(*(volatile unsigned int *)reg) >> ((pin % 10) * 3)) & 7;
    }

    return val;

    AROS_LIBFUNC_EXIT
}

/* Bank 0 interrupt: ack the latched edges, then run the handlers */
static void gpio_irq(void *data, void *unused)
{
    struct GPIOBase *GPIOBase = data;
    IPTR rp1 = GPIOBase->gpio_rp1_bar1;
    ULONG pending;
    unsigned int pin;
#ifdef __aarch64__
    UQUAD daif;

    /* Signal() in a handler unmasks IRQs; stay masked, as pl011bt does */
    asm volatile ("mrs %0, daif; msr daifset, #3" : "=r" (daif));
#endif

    INT_LOCK(GPIOBase);

    if (rp1)
    {
        pending = rd(rp1 + RP1_IO_BANK0 + RP1_GPIO_INTS) & GPIOBase->gpio_IntMask;
        for (pin = 0; pin < GPIO_INT_PINS; pin++)
            if (pending & (1 << pin))
                wr(rp1 + RP1_IO_BANK0 + RP1_ALIAS_SET + RP1_GPIO_CTRL(pin), RP1_CTRL_IRQRESET);
    }
    else
    {
        /* Clear every bank 0 event, or a stray one holds the line high */
        pending = rd(GPEDS0) & ((1 << GPIO_INT_PINS) - 1);
        wr(GPEDS0, pending);
        pending &= GPIOBase->gpio_IntMask;
    }

    for (pin = 0; pending; pin++, pending >>= 1)
    {
        struct Interrupt *is = GPIOBase->gpio_Handlers[pin];

        if ((pending & 1) && is)
            AROS_INTC1(is->is_Code, is->is_Data);
    }

    INT_UNLOCK(GPIOBase);

    /* RP1 resends the message if the bank is still asserted */
    if (rp1)
        wr(rp1 + RP1_PCIE_REG_SET + RP1_PCIE_MSIX_CFG(RP1_INT_IO_BANK0), RP1_MSIX_CFG_IACK);

#ifdef __aarch64__
    asm volatile ("msr daif, %0" :: "r" (daif));
#endif
}

/* Installed on first use, from task context: KrnAddIRQHandler allocates */
static BOOL gpio_irq_up(struct GPIOBase *GPIOBase)
{
    if (!GPIOBase->gpio_IRQ)
    {
        ULONG irq = IRQ_GPIO0;

        if (GPIOBase->gpio_is2712)
            irq = GPIOBase->gpio_rp1_irq;
        else if (GPIOBase->gpio_periiobase == BCM2711_PERIIOBASE)
            irq += BCM271X_GPUIRQ_OFFSET;

        if (irq)
            GPIOBase->gpio_IRQ = KrnAddIRQHandler(irq, gpio_irq, GPIOBase, NULL);

        D(bug("[GPIO] irq %u, handle 0x%p\n", (unsigned)irq, GPIOBase->gpio_IRQ));
    }
    return GPIOBase->gpio_IRQ != NULL;
}

static void set_handler(struct GPIOBase *GPIOBase, unsigned int pin, struct Interrupt *is)
{
    Disable();
    INT_LOCK(GPIOBase);
    GPIOBase->gpio_Handlers[pin] = is;
    if (is)
        GPIOBase->gpio_IntMask |= 1 << pin;
    else
        GPIOBase->gpio_IntMask &= ~(1 << pin);
    INT_UNLOCK(GPIOBase);
    Enable();
}

/* Edge detection for one pin; edges 0 turns it off. gpio_Sem held. */
static void set_edges(struct GPIOBase *GPIOBase, unsigned int pin, unsigned int edges)
{
    IPTR rp1 = GPIOBase->gpio_rp1_bar1;
    ULONG bit = 1 << pin;

    if (rp1)
    {
        IPTR io = rp1 + RP1_IO_BANK0;
        ULONG ctrl = rd(io + RP1_GPIO_CTRL(pin)) & ~RP1_CTRL_IRQ_MASK;

        if (!edges)
            wr(io + RP1_ALIAS_CLR + RP1_GPIO_INTE, bit);
        if (edges & GPIO_EDGE_RISING)
            ctrl |= RP1_CTRL_IRQ_RISING;
        if (edges & GPIO_EDGE_FALLING)
            ctrl |= RP1_CTRL_IRQ_FALLING;
        wr(io + RP1_GPIO_CTRL(pin), ctrl);
        wr(io + RP1_ALIAS_SET + RP1_GPIO_CTRL(pin), RP1_CTRL_IRQRESET);
        if (edges)
            wr(io + RP1_ALIAS_SET + RP1_GPIO_INTE, bit);
    }
    else
    {
        ULONG ren = rd(GPREN0) & ~bit;
        ULONG fen = rd(GPFEN0) & ~bit;

        if (edges & GPIO_EDGE_RISING)
            ren |= bit;
        if (edges & GPIO_EDGE_FALLING)
            fen |= bit;
        wr(GPEDS0, bit);
        wr(GPREN0, ren);
        wr(GPFEN0, fen);
    }
}

/*****************************************************************************

    NAME */
        AROS_LH3(BOOL, GPIOAddIntHandler,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),
                        AROS_LHA( unsigned int, edges, D1),
                        AROS_LHA( struct Interrupt *, handler, A0),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 6, Gpio)
/*  FUNCTION
        Call a handler whenever the pin sees the given edges.

    INPUTS
        pin - GPIO controller number from 0 through 27.
        edges - GPIO_EDGE_RISING, GPIO_EDGE_FALLING or GPIO_EDGE_BOTH.
        handler - is_Code is called as an AROS_INTH1 server with is_Data.

    RESULT
        TRUE if installed. FALSE if the pin is out of range or already has
        a handler, edges is empty, or the platform has no GPIO interrupt.

    NOTES
        One handler per pin; the first caller owns the pin's interrupt.
        The handler runs in interrupt context with IRQs masked: keep it
        short, Signal() a task and read the level with GPIOGet() if needed.
        It must not call any other gpio.resource function.

        Edges are not debounced. Configure the pin as input (and pull)
        with GPIOSetFunc() and GPIOSetPull() first.

    SEE ALSO
        GPIORemIntHandler(), GPIOGet()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    BOOL ok = FALSE;

    D(bug("[GPIO] %s(#%d,%d)\n", __PRETTY_FUNCTION__, pin, edges));

    if (pin >= GPIO_INT_PINS || !handler || !(edges & GPIO_EDGE_BOTH))
        return FALSE;
    if (GPIOBase->gpio_is2712 && !rp1_window(GPIOBase))
        return FALSE;

    ObtainSemaphore(&GPIOBase->gpio_Sem);
    if (!GPIOBase->gpio_Handlers[pin] && gpio_irq_up(GPIOBase))
    {
        set_handler(GPIOBase, pin, handler);
        set_edges(GPIOBase, pin, edges & GPIO_EDGE_BOTH);
        ok = TRUE;
    }
    ReleaseSemaphore(&GPIOBase->gpio_Sem);

    return ok;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH2(void, GPIORemIntHandler,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, pin, D0),
                        AROS_LHA( struct Interrupt *, handler, A0),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 7, Gpio)
/*  FUNCTION
        Stop edge detection on a pin and remove its handler.

    INPUTS
        pin - GPIO controller number from 0 through 27.
        handler - The handler GPIOAddIntHandler() installed on the pin.

    RESULT
        None. Nothing happens if handler is not the pin's handler.

    NOTES
        On return the handler is not running and will not be called again,
        so its memory may be freed.

    SEE ALSO
        GPIOAddIntHandler()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    D(bug("[GPIO] %s(#%d)\n", __PRETTY_FUNCTION__, pin));

    if (pin >= GPIO_INT_PINS || !handler)
        return;

    ObtainSemaphore(&GPIOBase->gpio_Sem);
    if (GPIOBase->gpio_Handlers[pin] == handler)
    {
        set_edges(GPIOBase, pin, 0);
        set_handler(GPIOBase, pin, NULL);
    }
    ReleaseSemaphore(&GPIOBase->gpio_Sem);

    AROS_LIBFUNC_EXIT
}

/* One lock for every driver sharing these registers; IRQs off for this CPU */
static ULONG soc_modify(struct GPIOBase *GPIOBase, ULONG block, ULONG size,
                        unsigned int reg, ULONG mask, ULONG val)
{
    IPTR addr = GPIOBase->gpio_periiobase + block + reg;
    ULONG old;

    if (!GPIOBase->gpio_is2712 || reg >= size || (reg & 3))
        return 0;

    Disable();
    SOC_LOCK(GPIOBase);
    old = rd(addr);
    if ((old ^ val) & mask)
        wr(addr, (old & ~mask) | (val & mask));
    SOC_UNLOCK(GPIOBase);
    Enable();

    return old;
}

/*****************************************************************************

    NAME */
        AROS_LH3(unsigned int, GPIOGIOModify,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, reg, D0),
                        AROS_LHA( unsigned int, mask, D1),
                        AROS_LHA( unsigned int, val, D2),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 8, Gpio)
/*  FUNCTION
        Change bits in a register of the BCM2712's own GPIO bank 0 (GIO),
        the bank that carries WL_ON, BT_ON and the power button.

    INPUTS
        reg - Register offset, such as GPIO_GIO_DATA or GPIO_GIO_IODIR.
        mask - Bits to change.
        val - New values for those bits.

    RESULT
        The register value before the change. 0 if the SoC is not a BCM2712
        or reg is not a register of the bank.

    NOTES
        Drivers sharing the bank must change it through this call: the
        read-modify-write is locked against other CPUs and interrupts.
        A mask of 0 just reads the register. Any context.

    SEE ALSO
        GPIOPinctrlModify()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    return soc_modify(GPIOBase, BCM2712_GIO0_OFFSET, BCM2712_GIO0_SIZE,
                      reg, mask, val);

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH3(unsigned int, GPIOPinctrlModify,

/*  SYNOPSIS */
                        AROS_LHA( unsigned int, reg, D0),
                        AROS_LHA( unsigned int, mask, D1),
                        AROS_LHA( unsigned int, val, D2),

/*  LOCATION */
                        struct GPIOBase *, GPIOBase, 9, Gpio)
/*  FUNCTION
        Change bits in a register of the BCM2712's pin controller for the
        GIO pins: function select and pull.

    INPUTS
        reg - Register offset. The layout differs between C0 and D0
              steppings; the caller knows which one it runs on.
        mask - Bits to change.
        val - New values for those bits.

    RESULT
        The register value before the change. 0 if the SoC is not a BCM2712
        or reg is out of range.

    NOTES
        Locked like GPIOGIOModify(), with the same lock. Any context.

    SEE ALSO
        GPIOGIOModify()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    return soc_modify(GPIOBase, BCM2712_PINCTRL_OFFSET, BCM2712_PINCTRL_SIZE,
                      reg, mask, val);

    AROS_LIBFUNC_EXIT
}

ADD2INITLIB(gpio_init, 0)
