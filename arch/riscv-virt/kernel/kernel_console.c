/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Polled 16550 console for the virt-riscv target (QEMU virt's
          ns16550a at 0x10000000, byte-wide registers).

    Every debug path ends here: bug() and KrnPutChar() through krnPutC()
    (kernel_debug.c), exec's RawPutChar() through KrnPutChar(), alerts
    through krnPutC(). Adapted from arch/riscv64-sbi/kernel/
    kernel_console.c (SBI calls replaced by the UART, 32-bit helpers).
*/

#include <inttypes.h>

#include "kernel_intern.h"

#define UART_BASE   0x10000000UL
#define UART_RBR    0       /* receive buffer (read)        */
#define UART_THR    0       /* transmit holding (write)     */
#define UART_LSR    5       /* line status                  */
#define LSR_DR      0x01    /* data ready                   */
#define LSR_THRE    0x20    /* transmit holding empty       */

static inline volatile uint8_t *uart_reg(int r)
{
    return (volatile uint8_t *)(UART_BASE + r);
}

static void uart_tx(char c)
{
    while (!(*uart_reg(UART_LSR) & LSR_THRE))
        ;
    *uart_reg(UART_THR) = (uint8_t)c;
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
    if (*uart_reg(UART_LSR) & LSR_DR)
        return *uart_reg(UART_RBR);
    return -1;
}
