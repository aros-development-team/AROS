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
    if (GPIOBase->gpio_is2712 && !GPIOBase->gpio_rp1_bar1)
    {
        struct RP1Base *rp1 = OpenResource("rp1.resource");

        if (rp1 && rp1->rp1_Present)
        {
            GPIOBase->gpio_rp1_bar1 = rp1->rp1_BAR1;
            D(bug("[GPIO] RP1 window 0x%p\n", (APTR)GPIOBase->gpio_rp1_bar1));
        }
    }
    return GPIOBase->gpio_rp1_bar1;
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

ADD2INITLIB(gpio_init, 0)
