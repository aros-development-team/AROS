/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    m68kemu.library - internal custom chip and CIA bus
*/
#ifndef M68KEMU_CHIPSET_H
#define M68KEMU_CHIPSET_H

#include <exec/types.h>

struct M68KEmuContext;
struct M68KPaula;
struct IORequest;

#define M68KEMU_CIA_BASE    0xBFD000    /* CIA-B page, CIA-A page */
#define M68KEMU_CIA_END     0xBFF000
#define M68KEMU_CUSTOM_BASE 0xDFF000
#define M68KEMU_CUSTOM_END  0xE00000

#define M68KEMU_VBL_STUB     0x140   /* 68k stub: save, call server, restore, rte */
#define M68KEMU_VBL_DATA     0x170   /* cell: is_Data (the stub is 42 bytes, 0x140-0x169) */
#define M68KEMU_VBL_CODE     0x174   /* cell: is_Code */
#define M68KEMU_CIA_STUB     0x190   /* 68k stub (34 bytes, 0x190-0x1B1) */
#define M68KEMU_CIA_DATA     0x1B4   /* cell: is_Data of the firing vector */
#define M68KEMU_CIA_CODE     0x1B8   /* cell: is_Code */

struct M68KCia
{
    UWORD ta_latch, tb_latch;
    UBYTE cra, crb, pra, prb, ddra, ddrb;
    ULONG tod_base;
};

struct M68KCiaTimer
{
    ULONG owner, code, data, next_e, period;
    BOOL armed;
};

struct M68KChipset
{
    /* CIA-A ($BFE001, odd bytes) and CIA-B ($BFD000, even bytes): ports,
       timers and TOD derived from the E clock on every read; writes only
       keep latches and control registers. */
    struct M68KCia cia[2];
    /* CIA timer interrupts (AddICRVector on the cia resources): a running
       timer that reaches zero runs the vector's code, as a level 6
       autovector while 68k code runs, from the thunk the program waits in
       otherwise */
    struct M68KCiaTimer cia_timer[2][2];
    UBYTE   cia_icr_enable[2];
    BOOL    cia_irq;            /* level 6 asserted, waiting for the stub to start */
    ULONG   cia_count;
    struct M68KPaula *paula;    /* the audio registers, forwarded to audio.device */
    ULONG   vbl_code;
    ULONG   vbl_data;
    ULONG   vbl_count;
    APTR    vbl_timerport;
    APTR    vbl_timerio;
    ULONG   vbl_last_lo, vbl_last_hi;
    ULONG   vbl_efreq;

    UWORD   dmacon, intena, intreq;

    /* Custom chip beam position counter (PAL: 313 lines × 227 clocks) */
    UWORD   beam_v;     /* vertical position 0-312 */
    UBYTE   beam_h;     /* horizontal position 0-226 */
    UBYTE   beam_lof;   /* long frame flag (toggled each frame) */

    ULONG cia_trace;           /* shared with the Image trace limit */
};

/* The byte callbacks skip the device decoder for ordinary memory. */
static inline BOOL m68k_chipset_mapped(ULONG addr)
{
    return (addr >= M68KEMU_CIA_BASE && addr < M68KEMU_CIA_END) ||
           (addr >= M68KEMU_CUSTOM_BASE && addr < M68KEMU_CUSTOM_END);
}

#ifdef __cplusplus
extern "C" {
#endif

void  m68k_chipset_start(struct M68KEmuContext *ctx);
/* Byte accesses decode CIA and custom chip addresses. Word accesses are
   custom chip only and take the word-aligned offset in the custom page. */
BOOL  m68k_chipset_read8(struct M68KEmuContext *ctx, ULONG addr, ULONG pc, UBYTE *value);
BOOL  m68k_chipset_write8(struct M68KEmuContext *ctx, ULONG addr, UBYTE value, ULONG pc);
UWORD m68k_chipset_read16(struct M68KEmuContext *ctx, UWORD reg);
void  m68k_chipset_write16(struct M68KEmuContext *ctx, UWORD reg, UWORD value);
UBYTE m68k_chipset_poll_irq(struct M68KEmuContext *ctx, ULONG pc, BOOL poll_clock);
BOOL  m68k_chipset_irq_vector(struct M68KEmuContext *ctx, int vector, ULONG addr);

void  m68k_vbl_add_server(struct M68KEmuContext *ctx, ULONG server);
void  m68k_vbl_remove_server(struct M68KEmuContext *ctx);
BOOL  m68k_vbl_due(struct M68KEmuContext *ctx);
void  m68k_vbl_close(struct M68KEmuContext *ctx);
ULONG m68k_eclock_now(struct M68KEmuContext *ctx, ULONG *freq);
ULONG m68k_cia_vector(struct M68KEmuContext *ctx, int chip, ULONG bit, ULONG server, BOOL add);
UBYTE m68k_cia_able(struct M68KEmuContext *ctx, int chip, ULONG mask);
BOOL  m68k_cia_armed(struct M68KEmuContext *ctx);
ULONG m68k_cia_next_us(struct M68KEmuContext *ctx);
BOOL  m68k_cia_due(struct M68KEmuContext *ctx, ULONG *code, ULONG *data);

void  m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io);
BOOL  m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io);
void  m68k_paula_free(struct M68KEmuContext *ctx);

#ifdef __cplusplus
}
#endif

#endif
