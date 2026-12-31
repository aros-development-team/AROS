/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: PL011 console for the rp2350-riscv target (UART0, 115200 8N1;
          kernel_startup.c sets up its clock, the board's pins and the
          baud rate).

    Every debug path ends here: bug() and KrnPutChar() through krnPutC()
    (kernel_debug.c), exec's RawPutChar() through KrnPutChar(), alerts
    through krnPutC(). Output is polled. Input is taken by the UART's
    receive interrupt into a ring once kernel.resource is up
    (krnUartRxInit()), so that typed bytes are kept while nothing reads;
    KrnMayGetChar() (krnUartGetC()) reads the ring first and the UART's
    FIFO after it, so input still works before the interrupt is set up
    and with interrupts off. Adapted from arch/riscv-virt/kernel/
    kernel_console.c (16550 replaced by the PL011).
*/

#include <inttypes.h>
#include <asm/cpu.h>

#include "kernel_intern.h"

#define __KERNEL_NOLIBBASE__
#include <kernel_base.h>
#include <kernel_globals.h>
#include <proto/kernel.h>

/* Bytes put in the ring, dropped with it full, received in error */
volatile ULONG __rp2350_rx_irq;
volatile ULONG __rp2350_rx_dropped;
volatile ULONG __rp2350_rx_errors;

static inline volatile uint32_t *uart_reg(int r)
{
    return (volatile uint32_t *)(RP2350_UART0_BASE + r);
}

static void uart_tx(char c)
{
    while (*uart_reg(PL011_FR) & PL011_FR_TXFF)
        ;
    *uart_reg(PL011_DR) = (uint8_t)c;
}

void krnUartPutC(char c)
{
    if (c == '\n')
        uart_tx('\r');
    uart_tx(c);
}

/*
 * The receive ring. The indices run free (a slot is index & mask) and
 * the ring is full when they are RX_RING_SIZE apart, so it holds all
 * its slots. rxHead is written only by the interrupt handler, rxTail
 * only by krnUartGetC() with interrupts masked: one core, no atomics.
 */
#define RX_RING_SIZE    256     /* a power of two */

static UBYTE rxRing[RX_RING_SIZE];
static volatile uint32_t rxHead, rxTail;

#define PL011_DR_ERRORS (PL011_DR_FE | PL011_DR_PE | PL011_DR_BE | PL011_DR_OE)

/*
 * The receive interrupt (receive level or timeout): empties the FIFO
 * into the ring, dropping and counting what doesn't fit, since emptying
 * the FIFO is what clears the interrupt. ICR is written only for the
 * error bits, which raise no interrupt here (IMSC enables receive and
 * timeout only): it clears their raw status.
 */
static void uart_rx_irq(void *data, void *data2)
{
    (void)data; (void)data2;
    while (!(*uart_reg(PL011_FR) & PL011_FR_RXFE))
    {
        uint32_t dr = *uart_reg(PL011_DR);

        if (dr & PL011_DR_ERRORS)
            __rp2350_rx_errors++;
        if (rxHead - rxTail < RX_RING_SIZE)
        {
            rxRing[rxHead & (RX_RING_SIZE - 1)] = (UBYTE)dr;
            rxHead++;
            __rp2350_rx_irq++;
        }
        else
            __rp2350_rx_dropped++;
    }
    *uart_reg(PL011_ICR) = PL011_INT_FE | PL011_INT_PE | PL011_INT_BE | PL011_INT_OE;
}

/*
 * Input from the receive interrupt: called once kernel.resource can
 * take a handler. Until then (and if it can't), input is polled.
 */
void krnUartRxInit(void)
{
    *uart_reg(PL011_IFLS) = PL011_IFLS_RX_HALF;
    if (!KrnAddIRQHandler(RP2350_IRQ_UART0, uart_rx_irq, NULL, NULL))
    {
        krnUartPutStr("[uart] no receive interrupt - input stays polled\n");
        return;
    }
    *uart_reg(PL011_IMSC) = PL011_INT_RX | PL011_INT_RT;
}

/*
 * The next console character, or -1 if none is pending: the ring's
 * oldest, else straight from the FIFO (the ring only ever holds bytes
 * older than those still in the FIFO, so the order holds).
 */
int krnUartGetC(void)
{
    unsigned int ie = rv_intr_disable();
    int c = -1;

    if (rxTail != rxHead)
    {
        c = rxRing[rxTail & (RX_RING_SIZE - 1)];
        rxTail++;
    }
    else if (!(*uart_reg(PL011_FR) & PL011_FR_RXFE))
    {
        uint32_t dr = *uart_reg(PL011_DR);

        if (dr & PL011_DR_ERRORS)
            __rp2350_rx_errors++;
        c = dr & 0xff;
    }
    rv_intr_restore(ie);
    return c;
}

void krnUartDrain(void)
{
    while (*uart_reg(PL011_FR) & PL011_FR_BUSY)
        ;
}
