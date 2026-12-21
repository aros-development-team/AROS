/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Polled PL011 console for the rp2350-riscv target (UART0,
          115200 8N1; kernel_startup.c sets up its clock, the board's
          pins and the baud rate).

    Every debug path ends here: bug() and KrnPutChar() through krnPutC()
    (kernel_debug.c), exec's RawPutChar() through KrnPutChar(), alerts
    through krnPutC(). Adapted from arch/riscv-virt/kernel/
    kernel_console.c (16550 replaced by the PL011).
*/

#include <inttypes.h>

#include "kernel_intern.h"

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

/* The next console character, or -1 if none is pending */
int krnUartGetC(void)
{
    if (!(*uart_reg(PL011_FR) & PL011_FR_RXFE))
        return *uart_reg(PL011_DR) & 0xff;
    return -1;
}

void krnUartDrain(void)
{
    while (*uart_reg(PL011_FR) & PL011_FR_BUSY)
        ;
}
