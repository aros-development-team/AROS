/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Machine-mode RISC-V kernel code shared by the M-mode platforms.

    The files in this directory see the platform only through what its
    kernel_intern.h provides, which includes this header:
      MMODE_TIMEBASE_HZ   mtime ticks per second
      MMODE_MTIMECMP      address of hart 0's 64-bit mtimecmp
      krnReadTime()       the time counter (riscv-native's krnRVReadTime())
    and krnUartPutC()/krnUartGetC() below (its kernel_console.c). A
    platform with no time CSR also defines
      MMODE_MTIME         address of the 64-bit mtime (two 32-bit words)
    and sets riscv-native's RVI_ReadTime to krnMTimeRead().
*/

#ifndef KERNEL_MMODE_H_
#define KERNEL_MMODE_H_

#include <inttypes.h>
#include <exec/types.h>

/* Polled console: the platform's kernel_console.c */
void krnUartPutC(char c);
int  krnUartGetC(void);

/* Output on krnUartPutC() (kernel_debug.c) */
void krnUartPutStr(const char *s);
void krnUartPutHex(uint32_t val);
void krnUartPutHex64(uint64_t val);
void krnUartPutHex8(unsigned char val);
void krnUartPutDec(uint32_t val);

struct ExceptionContext;

/* Timer tick (kernel_timer.c), from mtime/mtimecmp */
extern volatile uint32_t __timer_ticks;
extern uint32_t __timebase_freq;
UQUAD krnMTimeRead(void);      /* with MMODE_MTIME only */
void krnTimerInit(uint32_t timebase_hz, uint32_t tick_hz);
void krnTimerTick(struct ExceptionContext *ctx);

/* Command line words (kernel_tests.c) */
int krnArgMatch(const char *args, const char *word);

/* Self-tests (kernel_tests.c); the verdict bits */
#define FAIL_SCHED      1
#define FAIL_FPU        2
#define FAIL_PREEMPT    4
#define FAIL_EXEC       8
#define FAIL_DISABLE    16
#define FAIL_CACHE      32
int krnRunTests(const char *cmdline, unsigned int *fail);
void krnExecSmokeTest(unsigned int *fail);

#endif /* KERNEL_MMODE_H_ */
