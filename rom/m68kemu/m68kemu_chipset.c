/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kemu.library - custom chip and CIA register handling
*/
#include <aros/debug.h>
#include <exec/memory.h>
#include <devices/audio.h>
#include <devices/timer.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
#include <proto/timer.h>

#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"

#define CUSTOM_DMACON    0x096
#define CUSTOM_INTENA    0x09A
#define CUSTOM_INTREQ    0x09C
#define DMA_CONTROL_BITS 0x07FF
#define DMA_MASTER      0x0200
#define DMA_AUDIO       0x000F
#define INT_CONTROL_BITS 0x7FFF

static UWORD custom_setclr(UWORD old, UWORD value, UWORD mask)
{
    UWORD bits = value & mask;
    return (value & INTF_SETCLR) ? old | bits : old & ~bits;
}

void m68k_chipset_start(struct M68KEmuContext *ctx)
{
    /* A guest program starts under Exec with both master enables set. */
    ctx->chipset.dmacon = DMA_MASTER;
    ctx->chipset.intena = INTF_INTEN;
}

void m68k_vbl_add_server(struct M68KEmuContext *ctx, ULONG is)
{
    ctx->chipset.vbl_data = m68k_read32(ctx, is + 14);
    ctx->chipset.vbl_code = m68k_read32(ctx, is + 18);
    m68k_write32(ctx, M68KEMU_VBL_DATA, ctx->chipset.vbl_data);
    m68k_write32(ctx, M68KEMU_VBL_CODE, ctx->chipset.vbl_code);
    ctx->chipset.intena |= INTF_VERTB;
    if (ctx->trace_calls) bug("[m68kemu] VBL server installed: code %08lx data %08lx\n",
        (unsigned long)ctx->chipset.vbl_code, (unsigned long)ctx->chipset.vbl_data);
}

void m68k_vbl_remove_server(struct M68KEmuContext *ctx)
{
    if (ctx->trace_calls) bug("[m68kemu] VBL server removed after %lu VBLs\n", (unsigned long)ctx->chipset.vbl_count);
    ctx->chipset.vbl_code = 0;
    ctx->chipset.vbl_data = 0;
    ctx->chipset.intena &= ~INTF_VERTB;
}

/* ── Vertical blank clock ────────────────────────────────────────────
   A 50 Hz tick from timer.device's E clock; the CPU loop asks every few
   thousand instructions. */

BOOL m68k_vbl_due(struct M68KEmuContext *ctx)
{
    struct EClockVal ev;
    struct Device *TimerBase;
    ULONG elapsed;

    if (!ctx->chipset.vbl_timerio)
    {
        /* only ReadEClock() is used, so the port needs no signal: it would
           belong to the task that made it, and another may free the context */
        struct MsgPort *port = AllocMem(sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);
        struct timerequest *req = NULL;
        if (port)
        {
            port->mp_Node.ln_Type = NT_MSGPORT;
            port->mp_Flags = PA_IGNORE;
            NEWLIST(&port->mp_MsgList);
            req = (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest));
        }
        if (!req || OpenDevice((CONST_STRPTR)"timer.device", UNIT_ECLOCK, (struct IORequest *)req, 0) != 0)
        {
            bug("[m68kemu] no timer.device for the vertical blank clock\n");
            if (req) DeleteIORequest((struct IORequest *)req);
            if (port) FreeMem(port, sizeof(struct MsgPort));
            return FALSE;
        }
        ctx->chipset.vbl_timerport = port;
        ctx->chipset.vbl_timerio = req;
        TimerBase = req->tr_node.io_Device;
        (void)TimerBase;     /* used by the ReadEClock() macro */
        ctx->chipset.vbl_efreq = ReadEClock(&ev);
        ctx->chipset.vbl_last_lo = ev.ev_lo;
        ctx->chipset.vbl_last_hi = ev.ev_hi;
        return FALSE;
    }
    TimerBase = ((struct timerequest *)ctx->chipset.vbl_timerio)->tr_node.io_Device;
    (void)TimerBase;     /* used by the ReadEClock() macro */
    ReadEClock(&ev);
    elapsed = ev.ev_lo - ctx->chipset.vbl_last_lo;          /* wraps correctly for short intervals */
    if (ctx->chipset.vbl_efreq == 0)
    {
        bug("[m68kemu] VBL clock: ReadEClock reports frequency 0\n");
        ctx->chipset.vbl_efreq = 709379;
    }
    {
        static ULONG calls = 0;
        if ((++calls & 0x3FFF) == 0 && ctx->trace_calls)
            bug("[m68kemu] VBL clock: call %lu elapsed %lu ev_lo %lu last %lu\n", (unsigned long)calls,
                (unsigned long)elapsed, (unsigned long)ev.ev_lo, (unsigned long)ctx->chipset.vbl_last_lo);
    }
    if (elapsed < ctx->chipset.vbl_efreq / 50)
        return FALSE;
    if (ctx->chipset.vbl_count < 8 && ctx->trace_calls)
        bug("[m68kemu] VBL clock: due, elapsed %lu E ticks (freq %lu)\n", (unsigned long)elapsed, (unsigned long)ctx->chipset.vbl_efreq);
    ctx->chipset.vbl_last_lo = ev.ev_lo;
    ctx->chipset.vbl_last_hi = ev.ev_hi;
    return TRUE;
}

void m68k_vbl_close(struct M68KEmuContext *ctx)
{
    if (ctx->chipset.vbl_timerio)
    {
        CloseDevice((struct IORequest *)ctx->chipset.vbl_timerio);
        DeleteIORequest((struct IORequest *)ctx->chipset.vbl_timerio);
        ctx->chipset.vbl_timerio = NULL;
    }
    if (ctx->chipset.vbl_timerport)
    {
        FreeMem(ctx->chipset.vbl_timerport, sizeof(struct MsgPort));
        ctx->chipset.vbl_timerport = NULL;
    }
}

/* Current E clock (ev_lo) for the CIA model; opens the timer like m68k_vbl_due */
ULONG m68k_eclock_now(struct M68KEmuContext *ctx, ULONG *freq)
{
    struct EClockVal ev;
    struct Device *TimerBase;

    if (!ctx->chipset.vbl_timerio)
    {
        (void)m68k_vbl_due(ctx);
        if (!ctx->chipset.vbl_timerio)
        {
            if (freq) *freq = 709379;
            return 0;
        }
    }
    TimerBase = ((struct timerequest *)ctx->chipset.vbl_timerio)->tr_node.io_Device;
    ReadEClock(&ev);
    if (freq) *freq = ctx->chipset.vbl_efreq ? ctx->chipset.vbl_efreq : 709379;
    return ev.ev_lo;
}

/* ── CIA timers: the code of an AddICRVector() vector runs when a running
   timer reaches zero, at the E clock rate of its latch ── */
static void cia_timer_control(struct M68KEmuContext *ctx, int chip, int timer, UBYTE cr)
{
    struct M68KCiaTimer *t = &ctx->chipset.cia_timer[chip][timer];

    if (cr & 1)
    {
        ULONG latch = timer ? ctx->chipset.cia[chip].tb_latch : ctx->chipset.cia[chip].ta_latch;
        ULONG freq = 709379, now = m68k_eclock_now(ctx, &freq);

        /* the latch counts the Amiga's E clock; the timer runs on the native one */
        t->period = (ULONG)(((unsigned long long)((latch ? latch : 0x10000) + 1) * freq) / 709379);
        if (!t->period) t->period = 1;
        t->next_e = now + t->period;
        t->armed = TRUE;
    }
    else
        t->armed = FALSE;
}

static struct M68KCiaTimer *cia_live(struct M68KEmuContext *ctx, int chip, int timer)
{
    struct M68KCiaTimer *t = &ctx->chipset.cia_timer[chip][timer];
    return t->armed && t->code && (ctx->chipset.cia_icr_enable[chip] & (1 << timer)) ? t : NULL;
}

BOOL m68k_cia_armed(struct M68KEmuContext *ctx)
{
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 2; k++)
            if (cia_live(ctx, c, k))
                return TRUE;
    return FALSE;
}

/* microseconds until the earliest timer is due, 0 when one is */
ULONG m68k_cia_next_us(struct M68KEmuContext *ctx)
{
    ULONG freq = 709379, now = m68k_eclock_now(ctx, &freq);
    LONG best = -1;

    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 2; k++)
        {
            struct M68KCiaTimer *t = cia_live(ctx, c, k);
            LONG left;
            if (!t) continue;
            left = (LONG)(t->next_e - now);
            if (left <= 0) return 0;
            if (best < 0 || left < best) best = left;
        }
    if (best < 0) return 0xFFFFFFFF;
    return (ULONG)(((unsigned long long)best * 1000000ULL) / (freq ? freq : 709379)) + 1;
}

/* a timer that is due: its vector, and the timer runs on or stops */
BOOL m68k_cia_due(struct M68KEmuContext *ctx, ULONG *code, ULONG *data)
{
    ULONG now = m68k_eclock_now(ctx, NULL);

    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 2; k++)
        {
            struct M68KCiaTimer *t = cia_live(ctx, c, k);
            UBYTE *cr = k ? &ctx->chipset.cia[c].crb : &ctx->chipset.cia[c].cra;
            if (!t || (LONG)(now - t->next_e) < 0) continue;
            *code = t->code;
            *data = t->data;
            if (*cr & 8)                        /* one-shot */
            {
                t->armed = FALSE;
                *cr &= ~1;
            }
            else
            {
                t->next_e += t->period;
                if ((LONG)(now - t->next_e) > (LONG)(t->period * 4))
                    t->next_e = now + t->period;    /* far behind: from now */
            }
            ctx->chipset.cia_count++;
            return TRUE;
        }
    return FALSE;
}

/* ── ciaa.resource, ciab.resource: AddICRVector(D0=bit, A1=interrupt) gives
   a timer its code, which runs each time the timer reaches zero (the
   emulator's CIA timers count the E clock); the other sources never fire ── */
ULONG m68k_cia_vector(struct M68KEmuContext *ctx, int chip, ULONG bit, ULONG is, BOOL add)
{
    struct M68KCiaTimer *t;

    if (bit > 1 || !is)
        return 0;
    t = &ctx->chipset.cia_timer[chip][bit];
    if (add)
    {
        if (t->owner)
            return t->owner;
        t->owner = is;
        t->code = m68k_read32(ctx, is + 18);
        t->data = m68k_read32(ctx, is + 14);
        ctx->chipset.cia_icr_enable[chip] |= 1 << bit;
        if (ctx->trace_calls)
            bug("[m68kemu] cia%c timer %c vector: code %08lx data %08lx\n", 'a' + chip, 'A' + bit,
                (unsigned long)t->code, (unsigned long)t->data);
        return 0;
    }
    if (t->owner == is)
    {
        t->owner = t->code = t->data = 0;
        t->armed = FALSE;
    }
    return 0;
}

UBYTE m68k_cia_able(struct M68KEmuContext *ctx, int chip, ULONG mask)
{
    UBYTE old = ctx->chipset.cia_icr_enable[chip];

    if (mask & 0x80)
        ctx->chipset.cia_icr_enable[chip] |= mask & 0x1F;
    else
        ctx->chipset.cia_icr_enable[chip] &= ~(mask & 0x1F);
    return old;
}

static UBYTE custom_irq_level(UWORD pending)
{
    if (pending & (INTF_EXTER | INTF_INTEN)) return 6;
    if (pending & (INTF_DSKSYNC | INTF_RBF)) return 5;
    if (pending & (INTF_AUD3 | INTF_AUD2 | INTF_AUD1 | INTF_AUD0)) return 4;
    if (pending & (INTF_BLIT | INTF_VERTB | INTF_COPER)) return 3;
    if (pending & INTF_PORTS) return 2;
    if (pending & (INTF_SOFTINT | INTF_DSKBLK | INTF_TBE)) return 1;
    return 0;
}

UBYTE m68k_chipset_poll_irq(struct M68KEmuContext *ctx, ULONG pc, BOOL poll_clock)
{
    struct M68KChipset *chip = &ctx->chipset;
    UWORD pending;

    if (poll_clock && m68k_vbl_due(ctx))
    {
        chip->intreq |= INTF_VERTB;
        chip->vbl_count++;
    }
    if (ctx->disable)
        return 0;

    pending = (chip->intena & INTF_INTEN) ? chip->intena & chip->intreq : 0;
    /* Keep one CIA vector ready and let a due VBlank run ahead of a new
       timer. Preserve the code and data cells while the stub uses them. */
    if (poll_clock && !chip->cia_irq && !(pending & INTF_VERTB) &&
        (pc < M68KEMU_CIA_STUB || pc >= M68KEMU_CIA_DATA))
    {
        ULONG code, data;
        if (m68k_cia_due(ctx, &code, &data))
        {
            m68k_write32_raw(ctx, M68KEMU_CIA_DATA, data);
            m68k_write32_raw(ctx, M68KEMU_CIA_CODE, code);
            chip->cia_irq = TRUE;
        }
    }
    if (chip->cia_irq && (chip->intena & INTF_INTEN))
        return 6;
    return custom_irq_level(pending);
}

BOOL m68k_chipset_irq_vector(struct M68KEmuContext *ctx, int vector, ULONG addr)
{
    struct M68KChipset *chip = &ctx->chipset;

    /* The default stubs can only call a registered VBlank or ready CIA
       server. A program's own vector handles its own chipset requests. */
    if (vector == 27 && addr == M68KEMU_VBL_STUB)
        return chip->vbl_code && (chip->intena & chip->intreq & INTF_VERTB);
    if (vector == 30)
    {
        BOOL cia = chip->cia_irq;
        chip->cia_irq = FALSE;
        return cia || addr != M68KEMU_CIA_STUB;
    }
    return TRUE;
}

/* ── The audio registers: a program that allocated its channels through
   audio.device and then writes AUD0-3 and DMACON itself plays through
   audio.device with its own allocation, a CMD_WRITE of the sample when
   DMA starts and one of the repeat part the program sets after that ── */
#define PAULA_AUD0   0x0A0

struct M68KPaulaChan
{
    ULONG lc;
    UWORD len, per, vol;
    BOOL have_length;
    BOOL dma;
    struct IOAudio *one, *rep, *ctl;
};

struct M68KPaula
{
    BOOL trace;
    struct MsgPort *port;
    struct Device *device;
    struct IORequest *holder;     /* the request that allocated the channels */
    UWORD key;
    ULONG mask;
    struct M68KPaulaChan ch[4];
};

BOOL m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io)
{
    return ctx->chipset.paula && ctx->chipset.paula->holder == io;
}

static void paula_reclaim(struct M68KPaula *p, struct IOAudio *io)
{
    if (!io->ioa_Request.io_Message.mn_Node.ln_Type)
        return;                                   /* never sent */
    if (!CheckIO((struct IORequest *)io))
        AbortIO((struct IORequest *)io);
    WaitIO((struct IORequest *)io);
    if (p->trace)
        bug("[m68kemu] paula: unit %lu cmd %u done, error %d\n", (unsigned long)(IPTR)io->ioa_Request.io_Unit,
            io->ioa_Request.io_Command, io->ioa_Request.io_Error);
    io->ioa_Request.io_Message.mn_Node.ln_Type = 0;
}

static struct IOAudio *paula_request(struct M68KPaula *p, int ch)
{
    struct IOAudio *io = AllocMem(sizeof(*io), MEMF_PUBLIC | MEMF_CLEAR);
    if (!io) return NULL;
    io->ioa_Request.io_Message.mn_ReplyPort = p->port;
    io->ioa_Request.io_Message.mn_Length = sizeof(*io);
    io->ioa_Request.io_Device = p->device;
    io->ioa_Request.io_Unit = (struct Unit *)(IPTR)(1 << ch);
    io->ioa_AllocKey = p->key;
    return io;
}

static void paula_stop(struct M68KPaula *p, struct M68KPaulaChan *c);
static void paula_update_dma(struct M68KEmuContext *ctx);

void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct IOAudio *ia = (struct IOAudio *)io;
    struct M68KPaula *p = ctx->chipset.paula;
    ULONG mask = (ULONG)(IPTR)io->io_Unit & DMA_AUDIO;

    if (!p)
    {
        if (!(p = AllocMem(sizeof(*p), MEMF_PUBLIC | MEMF_CLEAR)))
            return;
        if (!(p->port = AllocMem(sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR)))
        {
            FreeMem(p, sizeof(*p));
            return;
        }
        p->port->mp_Node.ln_Type = NT_MSGPORT;
        p->port->mp_Flags = PA_IGNORE;
        NEWLIST(&p->port->mp_MsgList);
        ctx->chipset.paula = p;
    }
    p->trace = ctx->trace_calls;
    for (int ch = 0; ch < 4; ch++)
    {
        struct M68KPaulaChan *c = &p->ch[ch];
        if (c->dma && (p->device != io->io_Device || p->key != ia->ioa_AllocKey || !(mask & (1 << ch))))
        {
            paula_stop(p, c);
            c->dma = FALSE;
        }
    }
    p->device = io->io_Device;
    p->holder = io;
    if (p->trace)
        bug("[m68kemu] paula: audio.device channels %lu key %u\n", (unsigned long)(IPTR)io->io_Unit, ia->ioa_AllocKey);
    p->key = ia->ioa_AllocKey;
    p->mask = mask;
    for (int ch = 0; ch < 4; ch++)
    {
        struct M68KPaulaChan *c = &p->ch[ch];
        if (!c->one) c->one = paula_request(p, ch);
        if (!c->rep) c->rep = paula_request(p, ch);
        if (!c->ctl) c->ctl = paula_request(p, ch);
        if (c->one) { c->one->ioa_Request.io_Device = p->device; c->one->ioa_AllocKey = p->key; }
        if (c->rep) { c->rep->ioa_Request.io_Device = p->device; c->rep->ioa_AllocKey = p->key; }
        if (c->ctl) { c->ctl->ioa_Request.io_Device = p->device; c->ctl->ioa_AllocKey = p->key; }
    }
    paula_update_dma(ctx);
}

static void paula_send(struct M68KEmuContext *ctx, struct M68KPaula *p,
    struct M68KPaulaChan *c, struct IOAudio *io, UWORD cycles)
{
    ULONG length = (c->len ? c->len : 0x10000) * 2;

    if (!m68k_in_mem(ctx, c->lc, length))
        return;
    paula_reclaim(p, io);
    io->ioa_Request.io_Command = CMD_WRITE;
    io->ioa_Request.io_Flags = ADIOF_PERVOL;
    io->ioa_Data = ctx->mem + c->lc;
    io->ioa_Length = length;
    io->ioa_Period = c->per;
    io->ioa_Volume = c->vol;
    io->ioa_Cycles = cycles;
    io->ioa_Request.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (p->trace)
        bug("[m68kemu] paula: unit %lu write %08lx len %lu per %u vol %u cycles %u\n",
            (unsigned long)(IPTR)io->ioa_Request.io_Unit, (unsigned long)c->lc, (unsigned long)io->ioa_Length,
            io->ioa_Period, io->ioa_Volume, cycles);
    SendIO((struct IORequest *)io);
}

static void paula_control(struct M68KPaula *p, struct M68KPaulaChan *c, UWORD cmd)
{
    struct IOAudio *io = c->ctl;
    if (!io) return;
    paula_reclaim(p, io);
    io->ioa_Request.io_Command = cmd;
    io->ioa_Request.io_Flags = ADIOF_PERVOL;
    io->ioa_Period = c->per;
    io->ioa_Volume = c->vol;
    io->ioa_Request.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    DoIO((struct IORequest *)io);
    if (p->trace)
        bug("[m68kemu] paula: unit %lu cmd %u per %u vol %u -> error %d\n", (unsigned long)(IPTR)io->ioa_Request.io_Unit,
            cmd, io->ioa_Period, io->ioa_Volume, io->ioa_Request.io_Error);
    io->ioa_Request.io_Message.mn_Node.ln_Type = 0;
}

static void paula_stop(struct M68KPaula *p, struct M68KPaulaChan *c)
{
    if (c->one) paula_reclaim(p, c->one);
    if (c->rep) paula_reclaim(p, c->rep);
    paula_control(p, c, CMD_FLUSH);
}

static void paula_update_dma(struct M68KEmuContext *ctx)
{
    struct M68KPaula *p = ctx->chipset.paula;
    UWORD dmacon = ctx->chipset.dmacon;
    ULONG active;

    if (!p || !p->device)
        return;
    p->trace = ctx->trace_calls;
    active = (dmacon & DMA_MASTER) ? dmacon & p->mask : 0;
    for (int ch = 0; ch < 4; ch++)
    {
        struct M68KPaulaChan *c = &p->ch[ch];
        BOOL enabled = (active & (1 << ch)) && c->one && c->rep && c->have_length;
        if (enabled == c->dma)
            continue;
        c->dma = enabled;
        if (enabled)
            paula_send(ctx, p, c, c->one, 1);
        else
            paula_stop(p, c);
    }
}

static void paula_write(struct M68KEmuContext *ctx, UWORD reg, UWORD val)
{
    struct M68KPaula *p = ctx->chipset.paula;
    int ch;

    if (!p || !p->device)
        return;
    p->trace = ctx->trace_calls;
    ch = (reg - PAULA_AUD0) >> 4;
    {
        struct M68KPaulaChan *c = &p->ch[ch];
        switch (reg & 15)
        {
        case 0:  c->lc = (c->lc & 0xFFFF) | ((ULONG)(val & 0x1F) << 16); break;
        case 2:  c->lc = (c->lc & 0xFFFF0000) | (val & 0xFFFE); break;
        case 4:
            c->len = val;
            /* the repeat part, set once the sample started: plays after it */
            if (c->dma)
                paula_send(ctx, p, c, c->rep, 0);
            else if (!c->have_length)
            {
                c->have_length = TRUE;
                paula_update_dma(ctx);
            }
            break;
        case 6:
            if (c->per == val) break;
            c->per = val;
            if (c->dma) paula_control(p, c, ADCMD_PERVOL);
            break;
        case 8:
            val &= 0x7F;
            if (val > 64) val = 64;
            if (c->vol == val) break;
            c->vol = val;
            if (c->dma) paula_control(p, c, ADCMD_PERVOL);
            break;
        default: break;
        }
    }
}

void m68k_paula_free(struct M68KEmuContext *ctx)
{
    struct M68KPaula *p = ctx->chipset.paula;
    struct Message *msg;

    if (!p) return;
    for (int ch = 0; ch < 4; ch++)
    {
        struct M68KPaulaChan *c = &p->ch[ch];
        if (c->dma && p->device) { c->dma = FALSE; paula_stop(p, c); }
        if (c->one) FreeMem(c->one, sizeof(struct IOAudio));
        if (c->rep) FreeMem(c->rep, sizeof(struct IOAudio));
        if (c->ctl) FreeMem(c->ctl, sizeof(struct IOAudio));
    }
    while ((msg = GetMsg(p->port)))
        ;
    FreeMem(p->port, sizeof(struct MsgPort));
    FreeMem(p, sizeof(*p));
    ctx->chipset.paula = NULL;
}

/* ── Custom chip register emulation ──────────────────────────── */

/* Advance beam position by 'ticks' color clocks (PAL: 313 lines × 227 clocks) */
static void beam_advance(struct M68KEmuContext *ctx, int ticks)
{
    ctx->chipset.beam_h += ticks;
    while (ctx->chipset.beam_h >= PAL_CLOCKS_PER_LINE)
    {
        ctx->chipset.beam_h -= PAL_CLOCKS_PER_LINE;
        ctx->chipset.beam_v++;
        if (ctx->chipset.beam_v >= PAL_LINES_PER_FRAME)
        {
            ctx->chipset.beam_v = 0;
            ctx->chipset.beam_lof ^= 1;
        }
    }
}

/* Read custom chip register (word-aligned addr relative to DFF000) */
UWORD m68k_chipset_read16(struct M68KEmuContext *ctx, UWORD reg)
{
    beam_advance(ctx, 2);
    switch (reg)
    {
        case 0x004: /* VPOSR */
            return ((UWORD)ctx->chipset.beam_lof << 15) |
                   ((ctx->chipset.beam_v >> 8) & 1);  /* PAL Agnus ID = 0x00 */
        case 0x006: /* VHPOSR */
            return ((UWORD)(ctx->chipset.beam_v & 0xFF) << 8) | ctx->chipset.beam_h;
        case 0x010: /* ADKCONR */
            return 0;
        case 0x016: /* POTGOR/POTINP */
            return POTGOR_DEFAULT; /* no buttons pressed */
        case 0x01C: /* INTENAR */
            return ctx->chipset.intena;
        case 0x01E: /* INTREQR */
            return ctx->chipset.intreq;
        case 0x002: /* DMACONR */
            return ctx->chipset.dmacon;
        default:
            return 0;
    }
}

void m68k_chipset_write16(struct M68KEmuContext *ctx, UWORD reg, UWORD val)
{
    switch (reg)
    {
        case CUSTOM_DMACON:
            ctx->chipset.dmacon = custom_setclr(ctx->chipset.dmacon, val, DMA_CONTROL_BITS);
            paula_update_dma(ctx);
            break;
        case CUSTOM_INTENA:
            ctx->chipset.intena = custom_setclr(ctx->chipset.intena, val, INT_CONTROL_BITS);
            break;
        case CUSTOM_INTREQ:
            ctx->chipset.intreq = custom_setclr(ctx->chipset.intreq, val, INT_CONTROL_BITS);
            break;
        case 0x02A: /* VPOSW */
            ctx->chipset.beam_lof = (val >> 15) & 1;
            ctx->chipset.beam_v =
                (ctx->chipset.beam_v & 0xFF) | ((val & 1) << 8);
            break;
        case 0x02C: /* VHPOSW */
            ctx->chipset.beam_v =
                (ctx->chipset.beam_v & 0x100) | (val >> 8);
            ctx->chipset.beam_h = val & 0xFF;
            break;
        default:
            if (reg >= PAULA_AUD0 && reg < PAULA_AUD0 + 4 * 16)
                paula_write(ctx, reg, val);
            break; /* other registers: ignored */
    }
}

static void cia_trace(struct M68KEmuContext *ctx, const char *what, ULONG addr, UBYTE val, ULONG pc)
{
    if (ctx->trace_calls && ctx->chipset.cia_trace < 24)
    {
        ctx->chipset.cia_trace++;
        bug("[m68kemu] CIA %s %08x val %02x at PC %08x\n", what, (unsigned)addr, (unsigned)val, (unsigned)pc);
    }
}

/* which CIA and register a byte access hits: A on odd $BFEx01, B on even $BFDx00 */
static BOOL cia_decode(ULONG addr, int *chip, int *reg)
{
    if ((addr & 0xFFFFF001u) == 0xBFE001) { *chip = 0; *reg = (addr >> 8) & 15; return TRUE; }
    if ((addr & 0xFFFFF001u) == 0xBFD000) { *chip = 1; *reg = (addr >> 8) & 15; return TRUE; }
    return FALSE;
}

static UBYTE cia_read(struct M68KEmuContext *ctx, int chip, int reg)
{
    ULONG freq = 709379;
    ULONG e = m68k_eclock_now(ctx, &freq);
    const struct M68KCia *c = &ctx->chipset.cia[chip];
    switch (reg)
    {
        case 0:  return c->pra ? c->pra : 0xFF;            /* PRA: no buttons, no disk change */
        case 1:  return c->prb;
        case 2:  return c->ddra;
        case 3:  return c->ddrb;
        case 4: case 5:                                   /* timer A, counting down at E rate */
        {
            UWORD latch = c->ta_latch ? c->ta_latch : 0xFFFF;
            UWORD v = (UWORD)(latch - (e % (latch + 1u)));
            return reg == 4 ? (UBYTE)v : (UBYTE)(v >> 8);
        }
        case 6: case 7:                                   /* timer B */
        {
            UWORD latch = c->tb_latch ? c->tb_latch : 0xFFFF;
            UWORD v = (UWORD)(latch - (e % (latch + 1u)));
            return reg == 6 ? (UBYTE)v : (UBYTE)(v >> 8);
        }
        case 8: case 9: case 10:                          /* TOD: A at 50 Hz, B at horizontal rate */
        {
            ULONG rate = chip ? 15625 : 50;
            ULONG tod = (ULONG)(((unsigned long long)e * rate) / freq) + c->tod_base;
            tod &= 0xFFFFFF;
            return (UBYTE)(tod >> ((reg - 8) * 8));
        }
        case 12: return 0;                                /* SDR */
        case 13: return 0;                                /* ICR: nothing pending */
        case 14: return c->cra;
        case 15: return c->crb;
        default: return 0;
    }
}

static void cia_write(struct M68KEmuContext *ctx, int chip, int reg, UBYTE val)
{
    struct M68KCia *c = &ctx->chipset.cia[chip];
    switch (reg)
    {
        case 0:  c->pra = val; break;
        case 1:  c->prb = val; break;
        case 2:  c->ddra = val; break;
        case 3:  c->ddrb = val; break;
        case 4:  c->ta_latch = (UWORD)((c->ta_latch & 0xFF00) | val); break;
        case 5:  c->ta_latch = (UWORD)((c->ta_latch & 0x00FF) | (val << 8)); break;
        case 6:  c->tb_latch = (UWORD)((c->tb_latch & 0xFF00) | val); break;
        case 7:  c->tb_latch = (UWORD)((c->tb_latch & 0x00FF) | (val << 8)); break;
        case 14: c->cra = val; cia_timer_control(ctx, chip, 0, val); break;
        case 15: c->crb = val; cia_timer_control(ctx, chip, 1, val); break;
        default: break;                                   /* TOD writes, SDR, ICR mask: ignored */
    }
}

BOOL m68k_chipset_read8(struct M68KEmuContext *ctx, ULONG addr, ULONG pc, UBYTE *value)
{
    int chip, reg;
    if (cia_decode(addr, &chip, &reg))
    {
        *value = cia_read(ctx, chip, reg);
        cia_trace(ctx, "read", addr, *value, pc);
        return TRUE;
    }
    if ((addr & CUSTOM_MASK) == CUSTOM_BASE)
    {
        UWORD word = m68k_chipset_read16(ctx, addr & 0xFFE);
        *value = (addr & 1) ? (UBYTE)word : (UBYTE)(word >> 8);
        return TRUE;
    }
    return FALSE;
}

BOOL m68k_chipset_write8(struct M68KEmuContext *ctx, ULONG addr, UBYTE value, ULONG pc)
{
    int chip, reg;
    if (cia_decode(addr, &chip, &reg))
    {
        cia_trace(ctx, "write", addr, value, pc);
        cia_write(ctx, chip, reg, value);
        return TRUE;
    }
    if ((addr & CUSTOM_MASK) == CUSTOM_BASE)
    {
        UWORD word_reg = addr & 0xFFE;
        /* On the OCS/ECS custom bus a CPU byte write drives both lanes. */
        if (word_reg == CUSTOM_DMACON || word_reg == CUSTOM_INTENA || word_reg == CUSTOM_INTREQ)
            m68k_chipset_write16(ctx, word_reg, ((UWORD)value << 8) | value);
        return TRUE;
    }
    return FALSE;
}
