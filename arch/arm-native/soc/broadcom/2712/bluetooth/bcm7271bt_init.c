/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: bcm7271bt.resource -- the BCM2712 UART wired to the on-board
          Bluetooth radio.

    On a Raspberry Pi 5 or 500 the radio does not hang off the PL011 that
    pl011bt.resource drives. It sits on the BCM2712's UARTA, a 16550-style
    "brcm,bcm7271-uart" at 96 MHz, on GPIO 24-27 of the SoC pin controller,
    with BT_ON on GIO 29. This resource owns that UART and the power line and
    offers the same calls as pl011bt.resource, so h4bthci.device and
    brcmbt.fwl run on top unchanged.

    No LPO here: on the BCM2712 boards the radio's 32.768 kHz clock is not
    the SoC's to start (sdio.resource does not start one for WiFi either).

    Resident initialisation only reads the device tree. Nothing is written
    until a client claims the resource and configures it.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <aros/kernel.h>
#include <aros/libcall.h>
#include <aros/macros.h>
#include <aros/symbolsets.h>

#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/gpio.h>
#include <proto/openfirmware.h>
#include <proto/bcm7271bt.h>

#include "bcm7271bt_private.h"

APTR KernelBase;
APTR GPIOBase;

/*
 * SoC pin controller fields per stepping, from raspberrypi/utils
 * pinctrl/gpiochip_bcm2712.c (BSD-3-Clause): uart0 is fsel 4, except RTS on
 * C0 (fsel 3). D0 (Pi 500, later Pi 5) packs the registers tighter.
 */
struct uarta_pin
{
    UBYTE pin, muxreg, muxbit, pullreg, pullbit, alt, pull;
};

#define PIN_PULL_NONE   0
#define PIN_PULL_UP     2
#define PIN_BT_ON       4       /* table index */
#define PIN_COUNT       5

static const struct uarta_pin uarta_c0_pins[PIN_COUNT] =
{
    { 24, 0x0c,  0, 0x24,  2, 3, PIN_PULL_NONE },   /* RTS */
    { 25, 0x0c,  4, 0x24,  4, 4, PIN_PULL_UP },     /* CTS */
    { 26, 0x0c,  8, 0x24,  6, 4, PIN_PULL_NONE },   /* TXD */
    { 27, 0x0c, 12, 0x24,  8, 4, PIN_PULL_UP },     /* RXD */
    { 29, 0x0c, 20, 0x24, 12, 0, PIN_PULL_NONE },   /* BT_ON */
};

static const struct uarta_pin uarta_d0_pins[PIN_COUNT] =
{
    { 24, 0x08,  0, 0x14, 12, 4, PIN_PULL_NONE },
    { 25, 0x08,  4, 0x14, 14, 4, PIN_PULL_UP },
    { 26, 0x08,  8, 0x14, 16, 4, PIN_PULL_NONE },
    { 27, 0x08, 12, 0x14, 18, 4, PIN_PULL_UP },
    { 29, 0x08, 20, 0x14, 22, 0, PIN_PULL_NONE },
};

static inline ULONG rd32(IPTR addr)
{
    return AROS_LE2LONG(*(volatile ULONG *)addr);
}

static inline void wr32(IPTR addr, ULONG value)
{
    *(volatile ULONG *)addr = AROS_LONG2LE(value);
}

#define UART_RD(b, r)       rd32((b)->bt_Base + (r))
#define UART_WR(b, r, v)    wr32((b)->bt_Base + (r), (v))

/* The registers are shared with sdio.resource: gpio.resource locks them. */
static void set_field(ULONG reg, ULONG shift, ULONG mask, ULONG value,
                      ULONG pin, const char *what)
{
    ULONG old = (GPIOPinctrlModify(reg, mask << shift, value << shift) >> shift) & mask;

    if (old != value)
        bug("[BCM7271BT] GPIO %lu %s %lu -> %lu\n", pin, what, old, value);
}

static void route_pin(const struct uarta_pin *p)
{
    set_field(p->muxreg, p->muxbit, 0xf, p->alt,
              p->pin, "fsel");
    set_field(p->pullreg, p->pullbit, 0x3, p->pull,
              p->pin, "pull");
}

static const struct uarta_pin *pins(struct BCM7271BTBase *BCM7271BTBase)
{
    return BCM7271BTBase->bt_D0 ? uarta_d0_pins : uarta_c0_pins;
}

/* Runs in interrupt context; the level IRQ drops once the FIFO is empty. */
static void bcm7271bt_rx_handler(void *data, void *unused)
{
    struct BCM7271BTBase *BCM7271BTBase = data;
    struct Task *task;
    ULONG head, lsr;

    (void)unused;
    head = BCM7271BTBase->bt_RXHead;

    while ((lsr = UART_RD(BCM7271BTBase, UART_LSR)) & UART_LSR_DR)
    {
        UBYTE c = UART_RD(BCM7271BTBase, UART_RBR);
        ULONG next = (head + 1) & (BCM7271BT_RX_RING - 1);

        if ((lsr & UART_LSR_ERR) && BCM7271BTBase->bt_RXErrors < 8)
        {
            BCM7271BTBase->bt_RXErrors++;
            bug("[BCM7271BT] rx status 0x%02lx%s\n", lsr & UART_LSR_ERR,
                (lsr & UART_LSR_OE) ? " OVERRUN" : "");
        }
        if (next == BCM7271BTBase->bt_RXTail)
        {
            BCM7271BTBase->bt_RXDropped++;
            continue;           /* keep draining, or the IRQ stays asserted */
        }
        BCM7271BTBase->bt_RXRing[head] = c;
        head = next;
    }
    /* A character timeout can stay raised with the FIFO empty: read it off. */
    if ((UART_RD(BCM7271BTBase, UART_IIR) & UART_IIR_ID) == UART_IIR_RX_TIMEOUT)
        (void)UART_RD(BCM7271BTBase, UART_RBR);

    /* Bytes before head, for a reader on another CPU. */
    __atomic_store_n(&BCM7271BTBase->bt_RXHead, head, __ATOMIC_RELEASE);

    task = BCM7271BTBase->bt_RXTask;
    if (task != NULL && head != BCM7271BTBase->bt_RXTail)
        Signal(task, BCM7271BTBase->bt_RXSigMask);
}

/*
 * BT_ON from the radio's shutdown-gpios, when they point at the SoC GIO.
 * Default: GIO 29, active high.
 */
static void find_power(struct BCM7271BTBase *BCM7271BTBase, APTR OpenFirmwareBase,
                       void *radio)
{
    void *prop, *gpio;
    const ULONG *cell;

    BCM7271BTBase->bt_PowerPin = 29;
    BCM7271BTBase->bt_PowerLow = FALSE;

    prop = OF_FindProperty(radio, "shutdown-gpios");
    if (!prop || OF_GetPropLen(prop) < 3 * sizeof(ULONG))
        return;

    cell = OF_GetPropValue(prop);
    gpio = OF_FindNodeByPhandle(AROS_BE2LONG(cell[0]));
    if (gpio && OF_IsCompatible(gpio, "brcm,brcmstb-gpio") &&
        OF_GetPropU32(gpio, "reg", 0) == (ULONG)(BCM2712_GIO_BASE & 0xffffffff) &&
        AROS_BE2LONG(cell[1]) < 32)
    {
        BCM7271BTBase->bt_PowerPin = AROS_BE2LONG(cell[1]);
        BCM7271BTBase->bt_PowerLow = (AROS_BE2LONG(cell[2]) & 1) != 0;
    }
    else
        bug("[BCM7271BT] shutdown-gpios not on the GIO, using GIO 29\n");
}

static int bcm7271bt_init(struct BCM7271BTBase *BCM7271BTBase)
{
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *uart, *radio = NULL;

    InitSemaphore(&BCM7271BTBase->bt_Sem);

    KernelBase = OpenResource("kernel.resource");
    GPIOBase = OpenResource("gpio.resource");
    if (!KernelBase || !OpenFirmwareBase || !GPIOBase)
        return FALSE;

    /*
     * Only BCM2712 boards carry this UART, and base and IRQ below are its.
     * dtoverlay=disable-bt disables the radio node, not the UART.
     */
    uart = OF_FindNodeByCompatible(NULL, "brcm,bcm7271-uart");
    if (uart && OF_IsAvailable(uart) &&
        OF_GetPropU32(uart, "reg", 0) == UARTA_DT_REG)
        while ((radio = OF_GetChild(uart, radio)) && !OF_IsAvailable(radio))
            ;
    if (!radio)
    {
        D(bug("[BCM7271BT] no enabled radio on UARTA, standing down\n"));
        return FALSE;
    }

    /* Unknown stepping: no Bluetooth beats the wrong layout on live pins. */
    if (OF_FindNodeByCompatible(NULL, "brcm,bcm2712d0-pinctrl"))
        BCM7271BTBase->bt_D0 = TRUE;
    else if (!OF_FindNodeByCompatible(NULL, "brcm,bcm2712c0-pinctrl") &&
             !OF_FindNodeByCompatible(NULL, "brcm,bcm2712-pinctrl"))
    {
        bug("[BCM7271BT] unknown BCM2712 pinctrl, standing down\n");
        return FALSE;
    }

    BCM7271BTBase->bt_Base = (IPTR)BCM2712_UARTA_BASE;
    find_power(BCM7271BTBase, OpenFirmwareBase, radio);
    BCM7271BTBase->bt_Caps = BCM7271BT_CAP_PRESENT | BCM7271BT_CAP_BAUD_CHANGE |
        BCM7271BT_CAP_POWER_CONTROL | BCM7271BT_CAP_RTS_CTS;

    bug("[BCM7271BT] ready: UARTA=0x%p irq=%lu %s power=gio%lu%s\n",
        (void *)BCM7271BTBase->bt_Base, (ULONG)IRQ_BCM2712_UARTA,
        BCM7271BTBase->bt_D0 ? "D0" : "C0", BCM7271BTBase->bt_PowerPin,
        BCM7271BTBase->bt_PowerLow ? " (active low)" : "");
    return TRUE;
}

/*****************************************************************************
    NAME
        unsigned int BCM7271BTGetAPIVersion(

    SYNOPSIS
        )

    FUNCTION
        Return the interface version of bcm7271bt.resource.

    RESULT
        BCM7271BT_API_VERSION, currently 1. Version 1 has the calls and the
        semantics of pl011bt.resource API 2, SetRxSignal included.

    SEE ALSO
        BCM7271BTGetCapabilities()

*****************************************************************************/
AROS_LH0(unsigned int, BCM7271BTGetAPIVersion,
    struct BCM7271BTBase *, BCM7271BTBase, 1, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    return BCM7271BT_API_VERSION;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        unsigned long BCM7271BTGetCapabilities(

    SYNOPSIS
        )

    FUNCTION
        Return the BCM7271BT_CAP_* flags. RX_INTERRUPT is added by the first
        BCM7271BTConfigure() that registers the receive handler.

    SEE ALSO
        BCM7271BTGetAPIVersion(), BCM7271BTConfigure()

*****************************************************************************/
AROS_LH0(unsigned long, BCM7271BTGetCapabilities,
    struct BCM7271BTBase *, BCM7271BTBase, 2, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    return BCM7271BTBase->bt_Caps;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        long BCM7271BTClaim(

    SYNOPSIS
        void *owner)

    FUNCTION
        Reserve the UART for a non-NULL owner token. Not recursive.

    RESULT
        BCM7271BT_OK, BCM7271BT_ERR_ARGUMENT or BCM7271BT_ERR_BUSY.

    SEE ALSO
        BCM7271BTRelease()

*****************************************************************************/
AROS_LH1(long, BCM7271BTClaim,
    AROS_LHA(void *, owner, A0),
    struct BCM7271BTBase *, BCM7271BTBase, 3, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    LONG result = BCM7271BT_OK;

    if (owner == NULL)
        return BCM7271BT_ERR_ARGUMENT;

    ObtainSemaphore(&BCM7271BTBase->bt_Sem);
    if (BCM7271BTBase->bt_Owner != NULL)
        result = BCM7271BT_ERR_BUSY;
    else
        BCM7271BTBase->bt_Owner = owner;
    ReleaseSemaphore(&BCM7271BTBase->bt_Sem);

    return result;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        void BCM7271BTRelease(

    SYNOPSIS
        void *owner)

    FUNCTION
        Mask the UART interrupt, drop RTS and release a matching claim. Does
        not power the radio down: call BCM7271BTSetPower(owner, 0) first.

    SEE ALSO
        BCM7271BTClaim(), BCM7271BTSetPower()

*****************************************************************************/
AROS_LH1(void, BCM7271BTRelease,
    AROS_LHA(void *, owner, A0),
    struct BCM7271BTBase *, BCM7271BTBase, 4, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    ObtainSemaphore(&BCM7271BTBase->bt_Sem);
    if (owner != NULL && BCM7271BTBase->bt_Owner == owner)
    {
        BCM7271BTBase->bt_RXTask = NULL;
        UART_WR(BCM7271BTBase, UART_IER, 0);
        UART_WR(BCM7271BTBase, UART_MCR, 0);
        BCM7271BTBase->bt_Owner = NULL;
        BCM7271BTBase->bt_Baud = 0;
    }
    ReleaseSemaphore(&BCM7271BTBase->bt_Sem);

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        long BCM7271BTConfigure(

    SYNOPSIS
        void *owner, unsigned long baud, unsigned long flags)

    FUNCTION
        Route the pins, set 8N1 at the given rate, empty both FIFOs and the
        receive ring, and arm the receive interrupt.

    INPUTS
        owner - Token holding the claim.
        baud - Nonzero rate; 96 MHz / 16 / baud must round to 1..65535.
        flags - BCM7271BT_CONFIG_RTS_CTS for hardware flow control.

    RESULT
        BCM7271BT_OK, BCM7271BT_ERR_ARGUMENT or BCM7271BT_ERR_NOT_OWNER.

    NOTES
        Waits for the transmitter to empty before changing the divisor, so a
        command sent at the old rate goes out whole. If CTS keeps it from
        draining, the queued bytes are discarded and the call still succeeds.

    SEE ALSO
        BCM7271BTClaim(), BCM7271BTGetCapabilities()

*****************************************************************************/
AROS_LH3(long, BCM7271BTConfigure,
    AROS_LHA(void *, owner, A0),
    AROS_LHA(unsigned long, baud, D0),
    AROS_LHA(unsigned long, flags, D1),
    struct BCM7271BTBase *, BCM7271BTBase, 5, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    const struct uarta_pin *p = pins(BCM7271BTBase);
    ULONG divisor, mcr, i;
    ULONG wait = BCM7271BT_WAIT_LIMIT;

    if (owner == NULL || baud == 0)
        return BCM7271BT_ERR_ARGUMENT;
    divisor = (UARTA_CLOCK_HZ + 8 * baud) / (16 * baud);
    if (divisor == 0 || divisor > 0xffff)
        return BCM7271BT_ERR_ARGUMENT;

    ObtainSemaphore(&BCM7271BTBase->bt_Sem);
    if (BCM7271BTBase->bt_Owner != owner)
    {
        ReleaseSemaphore(&BCM7271BTBase->bt_Sem);
        return BCM7271BT_ERR_NOT_OWNER;
    }

    for (i = 0; i < PIN_BT_ON; i++)
        route_pin(&p[i]);

    UART_WR(BCM7271BTBase, UART_IER, 0);
    while (!(UART_RD(BCM7271BTBase, UART_LSR) & UART_LSR_TEMT) && --wait != 0)
        ;
    if (wait == 0)
    {
        /* CTS held: drop what is queued rather than send it at the new rate. */
        bug("[BCM7271BT] configure: transmitter stuck, flushing\n");
        UART_WR(BCM7271BTBase, UART_MCR,
                UART_MCR_DTR | UART_MCR_RTS | UART_MCR_OUT2);
        UART_WR(BCM7271BTBase, UART_FCR, UART_FCR_ENABLE | UART_FCR_CLEAR_TX);
    }

    UART_WR(BCM7271BTBase, UART_LCR, UART_LCR_DLAB | UART_LCR_WLEN8);
    UART_WR(BCM7271BTBase, UART_DLL, divisor & 0xff);
    UART_WR(BCM7271BTBase, UART_DLM, divisor >> 8);
    UART_WR(BCM7271BTBase, UART_LCR, UART_LCR_WLEN8);
    UART_WR(BCM7271BTBase, UART_FCR, UART_FCR_ENABLE | UART_FCR_CLEAR_RX |
            UART_FCR_CLEAR_TX | UART_FCR_RX_HALF);

    /* Power-up and rate changes leave junk on the line; start empty. */
    for (i = 0; i < BCM7271BT_RX_RING &&
                (UART_RD(BCM7271BTBase, UART_LSR) & UART_LSR_DR); i++)
        (void)UART_RD(BCM7271BTBase, UART_RBR);
    BCM7271BTBase->bt_RXHead = 0;
    BCM7271BTBase->bt_RXTail = 0;
    BCM7271BTBase->bt_RXDropped = 0;
    BCM7271BTBase->bt_TXCredit = UART_TX_BURST;

    mcr = UART_MCR_DTR | UART_MCR_RTS | UART_MCR_OUT2;
    if (flags & BCM7271BT_CONFIG_RTS_CTS)
        mcr |= UART_MCR_AFE;
    UART_WR(BCM7271BTBase, UART_MCR, mcr);

    if (BCM7271BTBase->bt_RXIRQ == NULL)
    {
        BCM7271BTBase->bt_RXIRQ = KrnAddIRQHandler(IRQ_BCM2712_UARTA,
            bcm7271bt_rx_handler, BCM7271BTBase, SysBase);
        if (BCM7271BTBase->bt_RXIRQ != NULL)
            BCM7271BTBase->bt_Caps |= BCM7271BT_CAP_RX_INTERRUPT;
        else
            bug("[BCM7271BT] KrnAddIRQHandler(%lu) failed\n",
                (ULONG)IRQ_BCM2712_UARTA);
    }
    if (BCM7271BTBase->bt_RXIRQ != NULL)
        UART_WR(BCM7271BTBase, UART_IER, UART_IER_RDI);

    BCM7271BTBase->bt_Baud = baud;
    D(bug("[BCM7271BT] configure: baud=%lu divisor=%lu mcr=0x%02lx\n",
          baud, divisor, mcr));

    ReleaseSemaphore(&BCM7271BTBase->bt_Sem);
    return BCM7271BT_OK;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        long BCM7271BTSetPower(

    SYNOPSIS
        void *owner, unsigned long enabled)

    FUNCTION
        Drive BT_ON. The caller owns the power-up delay.

    RESULT
        BCM7271BT_OK, BCM7271BT_ERR_ARGUMENT or BCM7271BT_ERR_NOT_OWNER.

    SEE ALSO
        BCM7271BTConfigure()

*****************************************************************************/
AROS_LH2(long, BCM7271BTSetPower,
    AROS_LHA(void *, owner, A0),
    AROS_LHA(unsigned long, enabled, D0),
    struct BCM7271BTBase *, BCM7271BTBase, 6, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    LONG result = BCM7271BT_OK;

    if (owner == NULL)
        return BCM7271BT_ERR_ARGUMENT;

    ObtainSemaphore(&BCM7271BTBase->bt_Sem);
    if (BCM7271BTBase->bt_Owner != owner)
        result = BCM7271BT_ERR_NOT_OWNER;
    else
    {
        ULONG bit = 1UL << BCM7271BTBase->bt_PowerPin;

        /* The table entry is only right for the default pin. */
        if (BCM7271BTBase->bt_PowerPin == pins(BCM7271BTBase)[PIN_BT_ON].pin)
            route_pin(&pins(BCM7271BTBase)[PIN_BT_ON]);

        /* Level before direction, so the pin does not glitch. */
        GPIOGIOModify(GPIO_GIO_DATA, bit,
                      ((enabled != 0) ^ BCM7271BTBase->bt_PowerLow) ? bit : 0);
        GPIOGIOModify(GPIO_GIO_IODIR, bit, 0);
    }
    ReleaseSemaphore(&BCM7271BTBase->bt_Sem);

    return result;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        long BCM7271BTWrite(

    SYNOPSIS
        void *owner, const void *data, unsigned long length)

    FUNCTION
        Write as many bytes as the transmit FIFO accepts now, without waiting.

    RESULT
        Bytes accepted (zero is a short write, not an error), or
        BCM7271BT_ERR_ARGUMENT / BCM7271BT_ERR_NOT_OWNER.

    SEE ALSO
        BCM7271BTRead()

*****************************************************************************/
AROS_LH3(long, BCM7271BTWrite,
    AROS_LHA(void *, owner, A0),
    AROS_LHA(const void *, data, A1),
    AROS_LHA(unsigned long, length, D0),
    struct BCM7271BTBase *, BCM7271BTBase, 7, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    const UBYTE *bytes = data;
    ULONG written = 0;

    if (owner == NULL || (data == NULL && length != 0))
        return BCM7271BT_ERR_ARGUMENT;
    if (BCM7271BTBase->bt_Owner != owner)
        return BCM7271BT_ERR_NOT_OWNER;

    /*
     * No FIFO level register, only THRE (empty). Keep what is left of the
     * last burst as credit, so a short write does not block the next one
     * while CTS holds the FIFO -- the PL011 queues those too.
     */
    if (UART_RD(BCM7271BTBase, UART_LSR) & UART_LSR_THRE)
        BCM7271BTBase->bt_TXCredit = UART_TX_BURST;
    while (written < length && BCM7271BTBase->bt_TXCredit != 0)
    {
        UART_WR(BCM7271BTBase, UART_THR, bytes[written]);
        BCM7271BTBase->bt_TXCredit--;
        written++;
    }
    return (LONG)written;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        long BCM7271BTRead(

    SYNOPSIS
        void *owner, void *data, unsigned long capacity)

    FUNCTION
        Take available bytes from the interrupt-fed receive ring, without
        waiting.

    RESULT
        Bytes copied (zero means none yet), or BCM7271BT_ERR_ARGUMENT /
        BCM7271BT_ERR_NOT_OWNER.

    SEE ALSO
        BCM7271BTSetRxSignal(), BCM7271BTWrite()

*****************************************************************************/
AROS_LH3(long, BCM7271BTRead,
    AROS_LHA(void *, owner, A0),
    AROS_LHA(void *, data, A1),
    AROS_LHA(unsigned long, capacity, D0),
    struct BCM7271BTBase *, BCM7271BTBase, 8, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    UBYTE *bytes = data;
    ULONG read = 0, head, tail;

    if (owner == NULL || (data == NULL && capacity != 0))
        return BCM7271BT_ERR_ARGUMENT;
    if (BCM7271BTBase->bt_Owner != owner)
        return BCM7271BT_ERR_NOT_OWNER;

    head = __atomic_load_n(&BCM7271BTBase->bt_RXHead, __ATOMIC_ACQUIRE);
    tail = BCM7271BTBase->bt_RXTail;
    while (read < capacity && tail != head)
    {
        bytes[read++] = BCM7271BTBase->bt_RXRing[tail];
        tail = (tail + 1) & (BCM7271BT_RX_RING - 1);
    }
    /* The bytes are copied before the handler may reuse their slots. */
    __atomic_store_n(&BCM7271BTBase->bt_RXTail, tail, __ATOMIC_RELEASE);

    if (BCM7271BTBase->bt_RXDropped != 0)
    {
        bug("[BCM7271BT] rx ring overflow, %lu byte(s) dropped\n",
            (ULONG)BCM7271BTBase->bt_RXDropped);
        BCM7271BTBase->bt_RXDropped = 0;
    }
    return (LONG)read;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    NAME
        long BCM7271BTSetRxSignal(

    SYNOPSIS
        void *owner, struct Task *task, unsigned long sigmask)

    FUNCTION
        Have the receive interrupt signal a task when bytes arrive; NULL
        stops it. Read until BCM7271BTRead() returns zero before waiting.

    RESULT
        BCM7271BT_OK, BCM7271BT_ERR_ARGUMENT or BCM7271BT_ERR_NOT_OWNER.

    SEE ALSO
        BCM7271BTRead()

*****************************************************************************/
AROS_LH3(long, BCM7271BTSetRxSignal,
    AROS_LHA(void *, owner, A0),
    AROS_LHA(struct Task *, task, A1),
    AROS_LHA(unsigned long, sigmask, D0),
    struct BCM7271BTBase *, BCM7271BTBase, 9, Bcm7271bt)
{
    AROS_LIBFUNC_INIT

    long rc = BCM7271BT_OK;

    if (owner == NULL)
        return BCM7271BT_ERR_ARGUMENT;

    ObtainSemaphore(&BCM7271BTBase->bt_Sem);
    if (BCM7271BTBase->bt_Owner != owner)
        rc = BCM7271BT_ERR_NOT_OWNER;
    else
    {
        BCM7271BTBase->bt_RXTask = NULL;
        BCM7271BTBase->bt_RXSigMask = sigmask;
        BCM7271BTBase->bt_RXTask = task;
    }
    ReleaseSemaphore(&BCM7271BTBase->bt_Sem);
    return rc;

    AROS_LIBFUNC_EXIT
}

/* Without it the init is dropped and OpenResource() returns a zeroed base. */
ADD2INITLIB(bcm7271bt_init, 0)
