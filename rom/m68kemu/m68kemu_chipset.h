/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kemu.library - internal custom chip and CIA bus
*/
#ifndef M68KEMU_CHIPSET_H
#define M68KEMU_CHIPSET_H

#include <exec/types.h>
#include <hardware/intbits.h>

struct M68KEmuContext;
struct M68KChipsetTrace;
struct M68KPaula;
struct IORequest;
struct Task;

#define M68KEMU_CIA_BASE    0xBFD000    /* CIA-B page, CIA-A page */
#define M68KEMU_CIA_END     0xBFF000
#define M68KEMU_CUSTOM_BASE 0xDFF000
#define M68KEMU_CUSTOM_END  0xE00000

#define M68KEMU_RTE_ADDR     0x100
#define M68KEMU_IRQ_STUB     0x140  /* save registers and enter the dispatcher */
#define M68KEMU_IRQ_FIRST    0x144
#define M68KEMU_IRQ_CALL     0x146  /* jsr (a5) */
#define M68KEMU_IRQ_RETURN   0x148
#define M68KEMU_IRQ_EXIT     0x14A  /* restore registers and rte */
#define M68KEMU_IRQ_LEVELS   6

struct M68KIntServer;

struct M68KIntVector
{
    ULONG owner, code, data;
    struct M68KIntServer *servers;
};

/* A higher IPL can preempt this dispatch between guest instructions. */
struct M68KIrqDispatch
{
    struct M68KIntServer *next;
    struct Task *owner;
    UWORD mask, pending, shared;
    BYTE cia;
    UBYTE cia_pending;
};

struct M68KIrqCall
{
    ULONG code, data;
    UWORD mask;
};

struct M68KCiaTimer
{
    UWORD latch, counter;
    UBYTE control;
};

struct M68KCiaVector
{
    ULONG owner, code, data;
};

struct M68KCia
{
    struct M68KCiaTimer timer[2];
    struct M68KCiaVector vector[5];
    UBYTE pra, prb, ddra, ddrb;
    UBYTE icr_enable, icr_pending, icr_running;
    BOOL icr_irq;
    ULONG tod, tod_latch, tod_phase;
    BOOL tod_latched, tod_stopped;
};

struct M68KBlitWaiter;

struct M68KBlitNode
{
    struct M68KBlitNode *next;
    ULONG guest, graphics;
};

struct M68KBlitQueue
{
    struct M68KBlitNode *head, *tail;
};

struct M68KBlitter
{
    ULONG ptr[4];
    WORD mod[4];
    UWORD data[4], b_hold;
    UWORD con0, con1, first_mask, last_mask;
    UWORD height, width;
    BOOL busy, zero;

    struct Task *owner;
    struct M68KBlitWaiter *wait_head, *wait_tail;
    struct M68KBlitQueue queue[2];
    BOOL draining;
};

struct M68KChipset
{
    /* CIA-A ($BFE001, odd bytes) and CIA-B ($BFD000, even bytes). */
    struct M68KCia cia[2];
    ULONG   cia_last_e, cia_phase;
    UWORD   cia_requests;       /* Paula requests latched by the CIA lines */
    ULONG   cia_count;
    struct M68KPaula *paula;    /* the audio registers, forwarded to audio.device */
    struct M68KIntVector vectors[INTB_INTEN + 1];
    struct M68KIrqDispatch irq[M68KEMU_IRQ_LEVELS + 1];
    UBYTE irq_active;           /* one bit per IPL in service */
    ULONG   vbl_count;
    APTR    vbl_timerport;
    APTR    vbl_timerio;
    UQUAD   vbl_last;           /* first E tick on or after the last boundary */
    ULONG   vbl_phase;          /* excess at that tick in 1/50 of an E tick */
    ULONG   vbl_efreq;

    UWORD   dmacon, intena, intreq, adkcon;
    UWORD   intena_os;          /* startup enables visible only in INTENAR */
    struct M68KBlitter blitter;

    /* Custom chip beam position counter (PAL: 313 lines × 227 clocks) */
    UWORD   beam_v;     /* vertical position 0-312 */
    UBYTE   beam_h;     /* horizontal position 0-226 */
    UBYTE   beam_lof;   /* long frame flag (toggled each frame) */

    ULONG cia_trace;           /* shared with the Image trace limit */
    UBYTE regtrace_read;
    struct M68KChipsetTrace *regtrace; /* allocated only when tracing */
};

/* TRUE when task is currently servicing a chipset IRQ level (or an unowned
   synthetic level bit is set). Distinct from global chip->irq_active, which
   also keeps other tasks from entering an in-service or lower level while
   its owner waits on the GIL. */
static inline BOOL m68k_chipset_irq_active_for(const struct M68KChipset *chip, struct Task *task)
{
    UBYTE active = chip->irq_active;

    if (!active)
        return FALSE;
    for (unsigned level = 1; level <= M68KEMU_IRQ_LEVELS; level++)
        if ((active & (1U << level)) && (!chip->irq[level].owner || chip->irq[level].owner == task))
            return TRUE;
    return FALSE;
}

/* The byte callbacks skip the device decoder for ordinary memory. */
static inline BOOL m68k_chipset_mapped(ULONG addr)
{
    return (addr >= M68KEMU_CIA_BASE && addr < M68KEMU_CIA_END) ||
           (addr >= M68KEMU_CUSTOM_BASE && addr < M68KEMU_CUSTOM_END);
}

#ifdef __cplusplus
extern "C" {
#endif

/* Read DOS settings before queueing a Workbench startup message. */
void  m68k_chipset_settings(struct M68KEmuContext *ctx);
void  m68k_chipset_start(struct M68KEmuContext *ctx);
/* Byte accesses decode CIA and custom chip addresses. Word accesses are
   custom chip only and take the word-aligned offset in the custom page. */
BOOL  m68k_chipset_read8(struct M68KEmuContext *ctx, ULONG addr, ULONG pc, UBYTE *value);
BOOL  m68k_chipset_write8(struct M68KEmuContext *ctx, ULONG addr, UBYTE value, ULONG pc);
UWORD m68k_chipset_read16(struct M68KEmuContext *ctx, UWORD reg);
void  m68k_chipset_write16(struct M68KEmuContext *ctx, UWORD reg, UWORD value);
UBYTE m68k_chipset_poll_irq(struct M68KEmuContext *ctx, BOOL poll_clock, UWORD sr);
ULONG m68k_chipset_irq_vector(struct M68KEmuContext *ctx, int vector, ULONG addr);

ULONG m68k_chipset_set_int_vector(struct M68KEmuContext *ctx, ULONG source, ULONG interrupt);
void  m68k_chipset_add_int_server(struct M68KEmuContext *ctx, ULONG source, ULONG interrupt);
void  m68k_chipset_rem_int_server(struct M68KEmuContext *ctx, ULONG source, ULONG interrupt);
void  m68k_chipset_irq_start(struct M68KEmuContext *ctx, unsigned level);
BOOL  m68k_chipset_irq_next(struct M68KEmuContext *ctx, unsigned level, ULONG result,
                           struct M68KIrqCall *call);
unsigned m68k_chipset_irq_task_levels(const struct M68KChipset *chip, const struct Task *task);
void  m68k_chipset_irq_task_drop_levels(struct M68KEmuContext *ctx, struct Task *task, unsigned levels);
void  m68k_chipset_irq_task_drop(struct M68KEmuContext *ctx, struct Task *task);
void  m68k_chipset_close(struct M68KEmuContext *ctx);
void  m68k_blitter_free_nodes(struct M68KBlitNode *node);
void  m68k_blitter_task_drop(struct M68KEmuContext *ctx, struct Task *task);
BOOL  m68k_vbl_due(struct M68KEmuContext *ctx);
void  m68k_vbl_close(struct M68KEmuContext *ctx);
ULONG m68k_eclock_now(struct M68KEmuContext *ctx, ULONG *freq);
ULONG m68k_cia_vector(struct M68KEmuContext *ctx, int chip, ULONG bit, ULONG server, BOOL add);
UBYTE m68k_cia_able(struct M68KEmuContext *ctx, int chip, ULONG mask);
UBYTE m68k_cia_set(struct M68KEmuContext *ctx, int chip, ULONG mask);
BOOL  m68k_chipset_wait_armed(struct M68KEmuContext *ctx, void *cpu);
ULONG m68k_chipset_wait_us(struct M68KEmuContext *ctx, ULONG vbr, unsigned ipl);
unsigned m68k_chipset_wait_irq(struct M68KEmuContext *ctx, ULONG vbr, unsigned ipl);

void  m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io);
BOOL  m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io);
void  m68k_paula_free(struct M68KEmuContext *ctx);

#ifdef __cplusplus
}
#endif

#endif
