/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    m68kemu.library — device I/O for m68k programs. The program's IORequest
    (m68k layout) has a native twin; fields are copied in before each call
    and out after it unless the waiter was stopped. The device base's BeginIO and
    AbortIO vectors (and timer.device's functions) are thunks.
*/

#include <aros/debug.h>
#include <aros/asmcall.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <exec/lists.h>
#include <exec/ports.h>
#include <exec/errors.h>
#include <exec/interrupts.h>
#include <devices/timer.h>
#include <devices/audio.h>
#include <devices/clipboard.h>
#include <devices/console.h>
#include <devices/gameport.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <devices/keyboard.h>
#include <devices/newstyle.h>
#include <devices/trackdisk.h>
#include <proto/exec.h>
#if defined(__AROSEXEC_SMP__)
#include <proto/kernel.h>
#endif
#include <proto/dos.h>
#include <proto/timer.h>
#define __CONSOLE_NOLIBBASE__
#include <proto/console.h>
#include <proto/alib.h>
#include <string.h>

#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"

void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);

/* m68k IORequest: Message 0..19 (mn_ReplyPort 14), io_Device 20, io_Unit 24,
   io_Command 28, io_Flags 30, io_Error 31; IOStdReq: io_Actual 32,
   io_Length 36, io_Data 40, io_Offset 44; IOClipReq adds io_ClipID 48.
   timerequest: tv_secs 32, tv_micro 36 */
#define IO_MSGTYPE    8
#define IO_MSGPRI     9
#define IO_REPLYPORT 14
#define IO_MSGLENGTH 18
#define IO_DEVICE    20
#define IO_UNIT      24
#define IO_COMMAND   28
#define IO_FLAGS     30
#define IO_ERROR     31
#define IO_ACTUAL    32
#define IO_LENGTH    36
#define IO_DATA      40
#define IO_OFFSET    44
#define IO_CLIPID    48

/* Distinct from Intuition's Window->UserPort (4), ExecBase list (17) and generated layouts (20+) */
#define SHADOW_PORT_TWIN 19

enum { DEV_STD, DEV_TIMER, DEV_AUDIO, DEV_INPUT, DEV_CONSOLE, DEV_KEYBOARD, DEV_TRACKDISK, DEV_CLIPBOARD, DEV_GAMEPORT };

/* m68k IOAudio after the IORequest: ioa_AllocKey 32, ioa_Data 34,
   ioa_Length 38, ioa_Period 42, ioa_Volume 44, ioa_Cycles 46 */
#define IOA_ALLOCKEY 32
#define IOA_DATA     34
#define IOA_LENGTH   38
#define IOA_PERIOD   42
#define IOA_VOLUME   44
#define IOA_CYCLES   46
#define IOA_WRITEMSG 48
#define IOA_SIZE     68

/* devices whose request layout is translated; any other fails to open
   rather than handing a native device an m68k structure */
static const struct { const char *name; UBYTE kind; } known_devices[] = {
    { "timer.device", DEV_TIMER },
    { "audio.device", DEV_AUDIO },
    { "console.device", DEV_CONSOLE },
    { "input.device", DEV_INPUT },
    { "keyboard.device", DEV_KEYBOARD },
    { "gameport.device", DEV_GAMEPORT },
    { "trackdisk.device", DEV_TRACKDISK },
    { "clipboard.device", DEV_CLIPBOARD },
    { NULL, 0 }
};

static struct M68KIoMap *io_find(struct M68KEmuContext *ctx, ULONG m68k)
{
    ULONG i;
    for (i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].m68k == m68k && ctx->ioreqs[i].native) return &ctx->ioreqs[i];
    return NULL;
}

#if M68KEMU_MAX_IOREQS > 64
#error "M68KEMU_MAX_IOREQS exceeds the 64-slot child hold mask"
#endif

static void io_slot_done(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    ULONG slot = (ULONG)(m - ctx->ioreqs);

    /* A late waiter can still write the child's request. */
    if (m->waiters)
        return;
    m->departed = NULL;
    if (ctx->held_children)
        m68k_child_hold_clear(ctx, slot);
}

ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, APTR native)
{
    ULONG i;
    for (i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (m->native && m->native == native)
            return m->m68k;
        if (m->native && m->kind == DEV_AUDIO &&
            native == &((struct IOAudio *)m->native)->ioa_WriteMsg)
            return m->m68k + IOA_WRITEMSG;
    }
    return 0;
}

static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);
static void input_handler_complete(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);
static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task);

static BOOL input_handler_command(const struct M68KIoMap *m)
{
    return m->kind == DEV_INPUT &&
           (m->native->io_Command == IND_ADDHANDLER || m->native->io_Command == IND_REMHANDLER);
}

/* These two input.device commands take a struct timerequest. */
static BOOL io_takes_time(const struct M68KIoMap *m)
{
    return m->kind == DEV_TIMER ||
           (m->kind == DEV_INPUT &&
            (m->native->io_Command == IND_SETTHRESH || m->native->io_Command == IND_SETPERIOD));
}

/* A cleared IOClipReq need not have a declared length. */
static BOOL clip_id_fits(struct M68KEmuContext *ctx, ULONG addr)
{
    UWORD length = m68k_read16(ctx, addr + IO_MSGLENGTH);

    return (!length || length >= IO_CLIPID + 4) && m68k_in_mem(ctx, addr, IO_CLIPID + 4);
}

static BOOL io_in(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct IORequest *io = m->native;
    ULONG a = m->m68k;
    io->io_Flags   = ctx->mem[a + IO_FLAGS];
    /* input.device replies to some commands without setting an error. */
    io->io_Error   = 0;
    if (io_takes_time(m))
    {
        struct timerequest *tr = (struct timerequest *)io;
        tr->tr_time.tv_secs  = m68k_read32(ctx, a + IO_ACTUAL);
        tr->tr_time.tv_micro = m68k_read32(ctx, a + IO_LENGTH);
    }
    else if (m->kind == DEV_AUDIO)
    {
        struct IOAudio *ia = (struct IOAudio *)io;
        ULONG data = m68k_read32(ctx, a + IOA_DATA);
        io->io_Message.mn_Node.ln_Pri = (BYTE)ctx->mem[a + IO_MSGPRI];
        io->io_Unit      = (struct Unit *)(IPTR)m68k_read32(ctx, a + IO_UNIT);
        ia->ioa_AllocKey = (WORD)m68k_read16(ctx, a + IOA_ALLOCKEY);
        ia->ioa_Data     = data ? m68k_to_host(ctx, data) : NULL;
        ia->ioa_Length   = m68k_read32(ctx, a + IOA_LENGTH);
        ia->ioa_Period   = m68k_read16(ctx, a + IOA_PERIOD);
        ia->ioa_Volume   = m68k_read16(ctx, a + IOA_VOLUME);
        ia->ioa_Cycles   = m68k_read16(ctx, a + IOA_CYCLES);
    }
    else
    {
        struct IOStdReq *sr = (struct IOStdReq *)io;
        /* Input handlers and events have their own conversion. */
        ULONG data = input_handler_command(m) ||
                     (m->kind == DEV_INPUT && io->io_Command == IND_WRITEEVENT) ||
                     (m->kind == DEV_TRACKDISK && io->io_Command == TD_REMOVE)
                   ? 0 : m68k_read32(ctx, a + IO_DATA);
        ULONG length = m68k_read32(ctx, a + IO_LENGTH);
        if (m->kind == DEV_CONSOLE && io->io_Command == CMD_WRITE && length == (ULONG)-1)
        {
            /* Pass the measured length so the driver need not scan again. */
            if (!m68k_in_mem(ctx, data, 1))
                return FALSE;
            ULONG limit = ctx->mem_size - data;
            for (length = 0; length < limit && ctx->mem[data + length]; length++)
                ;
            if (length == limit)
                return FALSE;
        }
        else if (data && length && !m68k_in_mem(ctx, data, length))
            return FALSE;
        /* A rejected command can set only io_Error and leave this count intact. */
        sr->io_Actual = m68k_read32(ctx, a + IO_ACTUAL);
        sr->io_Length = length;
        sr->io_Data   = data ? m68k_to_host(ctx, data) : NULL;
        sr->io_Offset = m68k_read32(ctx, a + IO_OFFSET);
    }
    return TRUE;
}

static void audio_mirror_unported_start(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct IOAudio *audio = (struct IOAudio *)m->native;
    struct Message *start = &audio->ioa_WriteMsg;

    if (audio->ioa_Request.io_Command == CMD_WRITE &&
        (audio->ioa_Request.io_Flags & ADIOF_WRITEMESSAGE) &&
        !start->mn_ReplyPort && start->mn_Node.ln_Type == NT_FREEMSG &&
        m68k_in_mem(ctx, m->m68k, IOA_SIZE))
        ctx->mem[m->m68k + IOA_WRITEMSG + IO_MSGTYPE] = NT_FREEMSG;
}

void m68k_ioreq_out(struct M68KEmuContext *ctx, APTR native)
{
    ULONG a = m68k_ioreq_of(ctx, native), i;
    struct IORequest *io = native;
    if (!a) return;
    for (i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].native == native) break;
    if (i == M68KEMU_MAX_IOREQS) return;
    /* CheckIO can publish before the reply is removed. The program can
       already have reset the offset and ID when the collector gets here. */
    if (ctx->ioreqs[i].kind == DEV_CLIPBOARD && !ctx->ioreqs[i].refused &&
        !ctx->ioreqs[i].pending && !ctx->ioreqs[i].result_pending)
        return;
    ctx->ioreqs[i].pending = FALSE;
    ctx->ioreqs[i].result_pending = FALSE;
    ctx->mem[a + IO_ERROR] = (UBYTE)io->io_Error;
    ctx->mem[a + IO_FLAGS] = io->io_Flags;
    if (ctx->ioreqs[i].kind == DEV_CONSOLE)
        m68k_console_unit_out(ctx, &ctx->ioreqs[i]);
    if (ctx->ioreqs[i].refused)
    {
        ctx->mem[a + IO_MSGTYPE] = io->io_Message.mn_Node.ln_Type;
        return;
    }
    if (io_takes_time(&ctx->ioreqs[i]))
    {
        struct timerequest *tr = (struct timerequest *)io;
        m68k_write32(ctx, a + IO_ACTUAL, tr->tr_time.tv_secs);
        m68k_write32(ctx, a + IO_LENGTH, tr->tr_time.tv_micro);
    }
    else if (ctx->ioreqs[i].kind == DEV_AUDIO)
    {
        struct IOAudio *ia = (struct IOAudio *)io;
        ctx->mem[a + IO_MSGTYPE] = io->io_Message.mn_Node.ln_Type;
        audio_mirror_unported_start(ctx, &ctx->ioreqs[i]);
        m68k_write32(ctx, a + IO_UNIT, (ULONG)(IPTR)io->io_Unit);
        m68k_write16(ctx, a + IOA_ALLOCKEY, (UWORD)ia->ioa_AllocKey);
        m68k_write32(ctx, a + IOA_LENGTH, ia->ioa_Length);
        if (io->io_Command == CMD_READ)
            m68k_write32(ctx, a + IOA_DATA, m68k_ioreq_of(ctx, ia->ioa_Data));
        if ((io->io_Command == ADCMD_ALLOCATE && !io->io_Error && io->io_Unit) ||
            io->io_Command == ADCMD_FREE)
        {
            /* Paula can release the program lock: keep the slot marked so
               that no other task evicts and frees this request meanwhile. */
            struct M68KIoMap *slot = &ctx->ioreqs[i];
            BOOL *mark = NULL;

            if (!slot->draining)
                mark = &slot->draining;
            else if (slot->audio_owner && !slot->waiting)
                mark = &slot->waiting;
            if (mark)
                *mark = TRUE;
            if (io->io_Command == ADCMD_ALLOCATE)
                m68k_paula_attach(ctx, io);
            else if (m68k_paula_holder(ctx, io))
                m68k_paula_free(ctx);
            if (mark && slot->native == io && slot->m68k == a)
                *mark = FALSE;
        }
    }
    else
    {
        if (input_handler_command(&ctx->ioreqs[i]))
            ctx->mem[a + IO_MSGTYPE] = io->io_Message.mn_Node.ln_Type;
        m68k_write32(ctx, a + IO_ACTUAL, ((struct IOStdReq *)io)->io_Actual);
        if (ctx->ioreqs[i].kind == DEV_CLIPBOARD)
        {
            struct IOClipReq *clip = (struct IOClipReq *)io;
            m68k_write32(ctx, a + IO_OFFSET, clip->io_Offset);
            if (clip_id_fits(ctx, a))
                m68k_write32(ctx, a + IO_CLIPID, (ULONG)clip->io_ClipID);
        }
    }
}

/* The start and final replies refer to distinct guest messages. */
ULONG m68k_ioreq_getmsg(struct M68KEmuContext *ctx, struct Message *msg)
{
    ULONG addr = m68k_ioreq_of(ctx, msg);
    struct M68KIoMap *m;
    struct IORequest *io = NULL;

    if (!addr)
        return 0;
    m = io_find(ctx, addr);
    if (m && msg == &m->native->io_Message)
    {
        io = m->native;
        m->queued = FALSE;
        if (m->kind != DEV_AUDIO || m->pending)
            m68k_ioreq_out(ctx, msg);
        /* Paula can have released the program lock there. A close that was
           already in Paula can then have freed the request and its message. */
        if (m->native != io || m->m68k != addr)
            return addr;
        /* A late waiter can still write the submitter's request. */
        if (!m->waiters)
            m->submitter = NULL;
        if (m->kind != DEV_AUDIO && !m->refused && !input_handler_command(m))
        {
            /* GetMsg unlinked this reply. Tell a waiter, which must not
               unlink it again, and leave the slot hold to it. One can
               also come while the request is draining. A timer waiter
               looks at the queue mark, see io_collect(). */
            if (m->kind != DEV_TIMER && (m->waiting || m->waiters || m->draining))
                msg->mn_Node.ln_Type = NT_FREEMSG;
            if (!m->waiting && !m->waiters)
                io_slot_done(ctx, m);
            return addr;
        }
    }
    ctx->mem[addr + IO_MSGTYPE] = msg->mn_Node.ln_Type;
    msg->mn_Node.ln_Type = NT_FREEMSG;
    if (io)
        io_slot_done(ctx, m);
    return addr;
}

ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);

/* the native side of a program's reply port: a port it made itself in m68k
   memory (CreatePort, AllocSignal + AddPort) gets a native twin on the same
   task and signal bit, registered as its shadow so WaitPort/GetMsg find it */
struct MsgPort *m68k_port_twin(struct M68KEmuContext *ctx, ULONG mport, BOOL *own)
{
    struct MsgPort *port;

    *own = FALSE;
    if (!mport)
    {
        *own = TRUE;
        return CreateMsgPort();
    }
    if (!m68k_in_mem(ctx, mport, 34))
        return NULL;
    if ((port = (struct MsgPort *)shadow_lookup(ctx, mport)))
        return port;
    port = AllocVec(sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);
    if (!port)
        return NULL;
    port->mp_Node.ln_Type = NT_MSGPORT;
    port->mp_Flags = PA_SIGNAL;
    port->mp_SigBit = ctx->mem[mport + 15];
    port->mp_SigTask = FindTask(NULL);
#if defined(__AROSEXEC_SMP__)
    {
        APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
        (void)KernelBase;   /* used by the KrnSpinInit() macro */
        KrnSpinInit(&port->mp_SpinLock);
    }
#endif
    NEWLIST(&port->mp_MsgList);
    if (!shadow_register(ctx, mport, port, SHADOW_PORT_TWIN))
    {
        FreeVec(port);
        return NULL;
    }
    ctx->num_port_twins++;
    return port;
}

/* A port in program memory that has a native twin, as its shadow: it
   takes a message in a carrier like a port from CreateMsgPort() */
BOOL m68k_port_has_twin(struct M68KEmuContext *ctx, ULONG mport)
{
    for (ULONG i = 0; i < (ULONG)ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == mport)
            return ctx->shadow_map[i].type == SHADOW_PORT_TWIN && ctx->shadow_map[i].native_ptr;
    return FALSE;
}

/* The same question asked of the native port */
BOOL m68k_port_is_twin(const struct M68KEmuContext *ctx, const struct MsgPort *port)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == SHADOW_PORT_TWIN && ctx->shadow_map[i].native_ptr == port)
            return TRUE;
    return FALSE;
}

/* Mark a port twin that an untracked native holder (Window->UserPort,
   commodities object, WBStartup carrier, SendPkt) adopted: if its guest block
   is freed it is still forgotten and disarmed, but it stays allocated past
   M68KEmu_DestroyContext() because context teardown does not close those.
   A twin is on no Exec list, so its node is free for this: ln_Pri is the pin
   flag and ln_Succ links the retired twins. */
void m68k_port_twin_pin(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    if (!port)
        return;
    for (ULONG i = 0; i < (ULONG)ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == SHADOW_PORT_TWIN &&
            ctx->shadow_map[i].native_ptr == port)
        {
            port->mp_Node.ln_Pri = 1;
            return;
        }
}

/* A NULL guest reply port still needs a native queue. Bind its wakeup
   only while a synchronous native call may wait for a reply. */
static void io_port_task(struct MsgPort *port, struct Task *task)
{
#if defined(__AROSEXEC_SMP__)
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    (void)KernelBase;   /* used by the KrnSpinLock() and KrnSpinUnLock() macros */

    /* ReplyMsg snapshots the port's action and task under this lock. */
    Disable();
    KrnSpinLock(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
#endif
    port->mp_SigTask = task;
    port->mp_Flags = task ? PA_SIGNAL : PA_IGNORE;
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&port->mp_SpinLock);
    Enable();
#endif
}

/* Guest memory [start, end) is returning to the heap. Forget any native port
   twin whose guest MsgPort lived in that range so a later port allocated at
   the same address gets a fresh twin on the new task and signal bit. Keep the
   old native port allocated and disarmed (PA_IGNORE, mp_SigTask NULL) so any
   late reply from an in-flight request or external native caller lands safely
   without signalling the old task or using freed memory. Unpinned twins go on
   ctx->retired_twins to be freed in M68KEmu_DestroyContext() once teardown has
   stopped what can still reply to them. */
void m68k_port_twins_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    ULONG i = 0;
    UWORD left = 0;

    while (i < (ULONG)ctx->num_shadows)
    {
        ULONG addr = ctx->shadow_map[i].m68k_addr;

        if (ctx->shadow_map[i].type == SHADOW_PORT_TWIN &&
            addr >= start && addr < end)
        {
            struct MsgPort *port = (struct MsgPort *)ctx->shadow_map[i].native_ptr;

            /* Dropping the message can move this or another twin into
               an earlier slot. Start over only when the table changed. */
            if (port && m68k_idcmp_delete(ctx, port))
            {
                i = left = 0;
                continue;
            }
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            if (port)
            {
                io_port_task(port, NULL);
                if (!port->mp_Node.ln_Pri)
                {
                    port->mp_Node.ln_Succ = (struct Node *)ctx->retired_twins;
                    ctx->retired_twins = port;
                }
            }
            continue;
        }
        if (ctx->shadow_map[i].type == SHADOW_PORT_TWIN)
            left++;
        i++;
    }
    /* The walk saw every entry: the count is exact again, even if a
       shadow_remove() elsewhere dropped a twin without counting it. */
    ctx->num_port_twins = left;
}

static BOOL port_twin_in_ioreqs(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (!m->native)
            continue;
        if (m->native->io_Message.mn_ReplyPort == port)
            return TRUE;
        if (m->kind == DEV_AUDIO &&
            ((struct IOAudio *)m->native)->ioa_WriteMsg.mn_ReplyPort == port)
            return TRUE;
    }
    return FALSE;
}

/* Called from M68KEmu_DestroyContext() after input handlers, audio requests,
   other open devices (m68k_devices_cleanup) and DOS notifications have ended.
   Free every unpinned retired twin that no remaining IORequest still names as
   its reply port. A device that did not finish within the drain bound can
   keep its request and reply-port twin allocated. */
void m68k_port_twins_cleanup(struct M68KEmuContext *ctx)
{
    struct MsgPort *port = ctx->retired_twins;

    ctx->retired_twins = NULL;
    while (port)
    {
        struct MsgPort *next = (struct MsgPort *)port->mp_Node.ln_Succ;

        port->mp_Node.ln_Succ = NULL;
        if (!port_twin_in_ioreqs(ctx, port))
            FreeVec(port);
        port = next;
    }
}

static struct MsgPort *io_reply_port(struct M68KEmuContext *ctx, ULONG addr, BOOL *own)
{
    struct MsgPort *port;

    if (addr)
        return m68k_port_twin(ctx, addr, own);
    *own = TRUE;
    port = AllocVec(sizeof(*port), MEMF_PUBLIC | MEMF_CLEAR);
    if (port)
    {
        port->mp_Node.ln_Type = NT_MSGPORT;
        port->mp_SigBit = SIGB_M68KEMU;
#if defined(__AROSEXEC_SMP__)
        APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
        (void)KernelBase;   /* used by the KrnSpinInit() macro */
        KrnSpinInit(&port->mp_SpinLock);
#endif
        NEWLIST(&port->mp_MsgList);
        io_port_task(port, NULL);
    }
    return port;
}

/* Every native request is allocated with room for a port behind it, which
   lives as long as the request and signals nobody. See io_leave_port(). */
static void io_init_request(struct IORequest *io, ULONG size)
{
    struct MsgPort *port = (struct MsgPort *)((UBYTE *)io + size);

    io->io_Message.mn_Length = size;
    port->mp_Node.ln_Type = NT_MSGPORT;
    port->mp_Flags = PA_IGNORE;
#if defined(__AROSEXEC_SMP__)
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    (void)KernelBase;   /* used by the KrnSpinInit() macro */
    KrnSpinInit(&port->mp_SpinLock);
#endif
    NEWLIST(&port->mp_MsgList);
}

/* Called with the program lock held. A recursive release would leave
   the lock held, so refuse the marked copy at that depth. Limit the
   polling even at depth one: the Paula call holding the mark can stall. */
static BOOL io_wait_drained(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    enum { IO_MARK_WAIT_TICKS = 10 };
    IPTR native = (IPTR)m->native;
    ULONG addr = m->m68k;

    for (ULONG ticks = 0; m->draining; ticks++)
    {
        if (m->waiting || ctx->gil.depth != 1 || ticks == IO_MARK_WAIT_TICKS)
            return FALSE;
        m68k_gil_release(ctx);
        Delay(1);
        m68k_gil_obtain(ctx);
        if ((IPTR)m->native != native || m->m68k != addr)
            return FALSE;
    }
    return !m->waiting;
}

static BOOL audio_copy_idle(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct IORequest *io = m->native;

    if (!io || !m->audio_owner || m->waiters || m->waiting || m->draining || m->lost_process_port ||
        m->pending || ((struct IOAudio *)io)->ioa_WriteMsg.mn_Node.ln_Type == NT_REPLYMSG)
        return FALSE;
    ULONG addr = m->m68k;
    m->draining = TRUE;
    BOOL held = m68k_paula_holder(ctx, io);
    if (m->native != io || m->m68k != addr)
        return FALSE;
    m->draining = FALSE;
    if (held || !m->audio_owner || m->waiters || m->waiting || m->lost_process_port || m->pending ||
        ((struct IOAudio *)io)->ioa_WriteMsg.mn_Node.ln_Type == NT_REPLYMSG)
        return FALSE;
    return CheckIO(io) && io->io_Message.mn_Node.ln_Type != NT_REPLYMSG;
}

static void io_release(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    FreeVec(m->native);
    if (m->ownport)
        FreeVec(m->ownport);
    memset(m, 0, sizeof(*m));
    io_slot_done(ctx, m);
}

/* Only for a completed request's main reply under the program lock. A
   removed node can still say NT_REPLYMSG and even retain both links.
   Start at the live port's current head, never at the old neighbours.
   Serialize the search and removal exactly as Exec serializes GetMsg. */
static BOOL io_unlink_reply(struct M68KIoMap *m)
{
    struct Message *msg = &m->native->io_Message;
    struct MsgPort *port = msg->mn_ReplyPort;

    if (port && msg->mn_Node.ln_Type == NT_REPLYMSG)
    {
#if defined(__AROSEXEC_SMP__)
        APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
        (void)KernelBase;
#endif
        /* A cycle on a shared port must not keep interrupts disabled.
           On exhaustion the caller must keep both request and port. */
        ULONG left = 4096;
        Disable();
#if defined(__AROSEXEC_SMP__)
        KrnSpinLock(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
#endif
        struct List *list = &port->mp_MsgList;
        struct Node *n = list->lh_Head;
        while (n && n != (struct Node *)&list->lh_Tail && left)
        {
            if (n == &msg->mn_Node)
            {
                Remove(n);
                break;
            }
            n = n->ln_Succ;
            left--;
        }
        BOOL exhausted = !left && n && n != (struct Node *)&list->lh_Tail;
#if defined(__AROSEXEC_SMP__)
        KrnSpinUnLock(&port->mp_SpinLock);
#endif
        Enable();
        if (exhausted)
            return FALSE;
    }
    msg->mn_Node.ln_Type = NT_FREEMSG;
    m->queued = FALSE;
    m->submitter = NULL;
    return TRUE;
}

/* The caller still owns the port. Check every binding for active users
   before collecting replies. Never leave a pointer to a deleted port. */
BOOL m68k_devices_detach_port(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];
        struct IORequest *io = m->native;

        if (!io)
            continue;
        struct Message *start = m->kind == DEV_AUDIO ? &((struct IOAudio *)io)->ioa_WriteMsg : NULL;
        BOOL write_port = start && start->mn_ReplyPort == port;
        if (io->io_Message.mn_ReplyPort != port && !write_port)
            continue;
        if (m->waiters || m->waiting || m->draining || m->lost_process_port || !CheckIO(io) ||
            (start && (m->pending || m->queued)) ||
            (write_port && start->mn_Node.ln_Type == NT_REPLYMSG))
            return FALSE;
    }
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (!m->native)
            continue;
        if (m->kind == DEV_AUDIO)
        {
            struct Message *start = &((struct IOAudio *)m->native)->ioa_WriteMsg;
            if (start->mn_ReplyPort == port)
                start->mn_ReplyPort = NULL;
        }
        if (m->native->io_Message.mn_ReplyPort != port)
            continue;
        if (m->queued)
        {
            if (!io_unlink_reply(m))
                return FALSE;
            if (m->pending)
                m->result_pending = TRUE;
            m->pending = FALSE;
            io_slot_done(ctx, m);
        }
        m->native->io_Message.mn_ReplyPort = NULL;
        m->retry_reply_port = TRUE;
    }
    return TRUE;
}

/* Whether a request left after cleanup still has a console unit on this
   window, or replies to the window's port. An audio request has a second
   port, for its start message. */
BOOL m68k_devices_need_window(const struct M68KEmuContext *ctx, const struct Window *w)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        const struct M68KIoMap *m = &ctx->ioreqs[i];

        if (m->native &&
            (m->console_window == w ||
             (w->UserPort && (m->native->io_Message.mn_ReplyPort == w->UserPort ||
              (m->kind == DEV_AUDIO &&
               ((const struct IOAudio *)m->native)->ioa_WriteMsg.mn_ReplyPort == w->UserPort)))))
            return TRUE;
    }
    return FALSE;
}

/* A non-audio copy can be freed when nothing refers to its native request:
   no waiter or drain, not with the device, and no reply left on a port
   (queued). Keep a possible handler reply even if its queue mark was lost. */
static BOOL io_copy_idle(const struct M68KIoMap *m)
{
    return m->native && m->copy_owner && !m->waiters && !m->waiting && !m->draining &&
           !m->lost_process_port && !m->pending && !m->queued && CheckIO(m->native) &&
           !(input_handler_command(m) && m->native->io_Message.mn_Node.ln_Type == NT_REPLYMSG);
}

/* The device stays open while a copy of the open remains. */
static BOOL io_has_copy(const struct M68KEmuContext *ctx, const struct M68KIoMap *open)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].native && ctx->ioreqs[i].copy_owner == open)
            return TRUE;
    return FALSE;
}

/* Between transfers the native request can hold the only copy of an ID
   that CMD_UPDATE or the final read needs to release the unit. */
static BOOL io_holds_clip(const struct M68KIoMap *m)
{
    const struct IOClipReq *clip = (const struct IOClipReq *)m->native;
    return m->kind == DEV_CLIPBOARD && m->private_clip && clip->io_ClipID && clip->io_ClipID != -1;
}

static struct M68KIoMap *io_free_slot(struct M68KEmuContext *ctx)
{
    struct M68KIoMap *idle = NULL;

    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (!m->native)
            return m;
        /* Unrelated allocations must not evict a result still owed to a peer.
           Explicit reuse of the address can replace it. */
        if (!idle && !m->result_pending && !io_holds_clip(m) &&
            (io_copy_idle(m) || audio_copy_idle(ctx, m)))
            idle = m;
    }
    /* Nothing after the choice of an idle non-audio copy releases the lock. */
    if (idle && idle->copy_owner)
    {
        io_release(ctx, idle);
        return idle;
    }
    if (idle && m68k_release_copy(ctx, idle))
        return idle;
    return NULL;
}

static struct M68KIoMap *io_open_slot(struct M68KEmuContext *ctx, ULONG addr)
{
    struct M68KIoMap *m = io_find(ctx, addr);

    /* The program can open a request where it kept a copy. */
    if (m && m->copy_owner)
        return m68k_release_copy(ctx, m) ? m : NULL;
    if (m)
    {
        /* Opening on this address explicitly replaces the old copy. */
        if (!m->audio_owner || m->waiters || m->waiting || m->draining || m->lost_process_port)
            return NULL;
        struct IORequest *io = m->native;
        m->draining = TRUE;
        BOOL held = m68k_paula_holder(ctx, io);
        if (m->native != io || m->m68k != addr)
            return NULL;
        m->draining = FALSE;
        if (held || !m68k_release_copy(ctx, m))
            return NULL;
    }
    m = io_free_slot(ctx);
    if (!m || io_find(ctx, addr))
        return NULL;
    return m;
}

static BOOL audio_copy_reply_port(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    ULONG addr = m68k_read32(ctx, m->m68k + IO_REPLYPORT);
    struct MsgPort *twin;
    BOOL own;

    if (!addr && m->ownport)
        return TRUE;
    if (addr && !m68k_in_mem(ctx, addr, 34))
        return FALSE;
    twin = io_reply_port(ctx, addr, &own);
    if (!twin)
        return FALSE;
    if (m->ownport)
        FreeVec(m->ownport);
    m->ownport = own ? twin : NULL;
    m->native->io_Message.mn_ReplyPort = twin;
    return TRUE;
}

static struct M68KIoMap *audio_open_owner(struct M68KEmuContext *ctx, UWORD key,
                                         struct M68KIoMap *owner)
{
    if (owner && owner->close_deferred)
        owner = NULL;
    if (owner && (UWORD)((struct IOAudio *)owner->native)->ioa_AllocKey == key)
        return owner;

    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *entry = &ctx->ioreqs[i];

        if (entry->native && entry->kind == DEV_AUDIO && !entry->audio_owner &&
            !entry->close_deferred &&
            (!owner || (UWORD)((struct IOAudio *)entry->native)->ioa_AllocKey == key))
            owner = entry;
    }
    /* A copy can allocate its own key, or submit before it has one. */
    return owner;
}

/* A non-audio request keeps the native reply port m68k_OpenDevice() gave
   it, and io_in() does not read mn_ReplyPort. The program may set another
   port between requests, or free its port and build a new one at the same
   address, whose old twin m68k_port_twins_freed() has disarmed. So look
   the guest port up again each time the request is handed to the device,
   but only while the device does not hold it: not pending (set at submit,
   cleared on copy-out or stopped collection) and complete by CheckIO(). A
   request opened with no reply port keeps the bridge's own port, and a
   guest port that is now zero or outside memory leaves the native one as
   it is. If no native port can be had (no memory, shadow table full) the
   old one stays: the request still has a live port to be replied to. A
   request opened with a port outside the program's memory got the bridge's
   own port only for want of a real one: it takes the program's port once
   there is one. */
static void io_refresh_reply_port(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct MsgPort *port;
    ULONG addr;
    BOOL own;

    if ((m->ownport && !m->retry_reply_port) || m->pending || !CheckIO(m->native))
        return;
    /* CheckIO can report completion before WaitIO removes a private reply. */
    if (m->ownport && m->ownport->mp_MsgList.lh_Head == &m->native->io_Message.mn_Node)
        return;
    addr = m68k_read32(ctx, m->m68k + IO_REPLYPORT);
    if (!addr || !m68k_in_mem(ctx, addr, 34))
        return;
    port = m68k_port_twin(ctx, addr, &own);
    if (port && port != m->native->io_Message.mn_ReplyPort)
    {
        m->native->io_Message.mn_ReplyPort = port;
        if (m->ownport)
        {
            FreeVec(m->ownport);
            m->ownport = NULL;
        }
        m->retry_reply_port = FALSE;
    }
}

/* A copy carries the io_Device and io_Unit that OpenDevice() wrote into
   the request it was copied from. */
static BOOL io_copies(struct M68KEmuContext *ctx, const struct M68KIoMap *open, ULONG addr)
{
    return m68k_read32(ctx, addr + IO_DEVICE) == open->open_device &&
           m68k_read32(ctx, addr + IO_UNIT) == open->open_unit;
}

/* The non-audio open of this program that a request at addr is a copy of.
   An open that is being closed takes no new copy. */
static struct M68KIoMap *io_copy_owner(struct M68KEmuContext *ctx, ULONG addr)
{
    if ((addr & 1) || !m68k_in_mem(ctx, addr, IO_COMMAND + 2) || !m68k_read32(ctx, addr + IO_DEVICE))
        return NULL;
    const UWORD cmd = m68k_read16(ctx, addr + IO_COMMAND);
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (m->native && m->kind != DEV_AUDIO && !m->copy_owner && !m->close_deferred &&
            io_copies(ctx, m, addr) &&
            m68k_in_mem(ctx, addr, m->kind == DEV_TIMER || (m->kind == DEV_INPUT &&
                (cmd == IND_SETTHRESH || cmd == IND_SETPERIOD)) ? IO_DATA : IO_OFFSET + 4))
            return m;
    }
    return NULL;
}

/* A copy gets its own native request and reply port, chosen as for an
   open, and the native device and unit of its open. */
static struct M68KIoMap *io_new_copy(struct M68KEmuContext *ctx, ULONG addr, struct M68KIoMap *replace)
{
    struct M68KIoMap *owner = io_copy_owner(ctx, addr), *m = replace;
    struct IORequest *io;
    struct MsgPort *port;
    ULONG size, mport;
    BOOL own, retry;

    if (!owner || (replace && replace->waiters))
        return NULL;
    if (!replace)
    {
        m = io_free_slot(ctx);
        /* io_free_slot() can release the program lock: look again */
        if (!m || io_find(ctx, addr) || !(owner = io_copy_owner(ctx, addr)))
            return NULL;
    }
    size = owner->kind == DEV_TIMER ? sizeof(struct timerequest)
         : owner->kind == DEV_CLIPBOARD ? sizeof(struct IOClipReq) : sizeof(struct IOStdReq);
    io = AllocVec(size + sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);
    if (!io)
        return NULL;
    io_init_request(io, size);
    mport = m68k_read32(ctx, addr + IO_REPLYPORT);
    retry = mport && !m68k_in_mem(ctx, mport, 34);
    port = io_reply_port(ctx, retry ? 0 : mport, &own);
    if (!port)
    {
        FreeVec(io);
        return NULL;
    }
    io->io_Message.mn_ReplyPort = port;
    io->io_Device = owner->native->io_Device;
    io->io_Unit = owner->native->io_Unit;
    /* Keep the old result and reply intact until both allocations succeed. */
    if (replace)
    {
        if (m->queued && !io_unlink_reply(m))
        {
            if (own)
                FreeVec(port);
            FreeVec(io);
            return NULL;
        }
        io_release(ctx, m);
    }
    memset(m, 0, sizeof(*m));
    m->m68k = addr;
    m->native = io;
    m->kind = owner->kind;
    m->ownport = own ? port : NULL;
    m->retry_reply_port = retry;
    m->copy_owner = owner;
    return m;
}

/* TRUE if a submission would move the request to another reply port while a
   late waiter can still use the present one. The program could then delete
   that port, because no request names it any more. */
static BOOL io_port_held(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    const ULONG port = m68k_read32(ctx, m->m68k + IO_REPLYPORT);
    const BOOL copy = m->copy_owner || m->audio_owner;

    if (!m->waiters)
        return FALSE;
    /* The port went with its Process: any other would be a new one. */
    if (!m->native->io_Message.mn_ReplyPort)
        return TRUE;
    if (!port || !m68k_in_mem(ctx, port, 34))
        return copy && !m->ownport;
    /* Such an open keeps the port it was opened with. */
    if (!copy && !m->retry_reply_port && (m->ownport || m->kind == DEV_AUDIO))
        return FALSE;
    return shadow_lookup(ctx, port) != m->native->io_Message.mn_ReplyPort;
}

/* A copied request shares the device open and owns its own native message.
   Every submit path (BeginIO, DoIO, SendIO) starts here. */
static struct M68KIoMap *io_submit_map(struct M68KEmuContext *ctx, ULONG addr)
{
    struct M68KIoMap *m = io_find(ctx, addr);
    struct M68KIoMap *replace = NULL;

    if (m && !m->audio_owner)
    {
        if (!io_wait_drained(ctx, m) || m->lost_process_port || m->close_deferred || io_port_held(ctx, m) ||
            (m->copy_owner && m->copy_owner->close_deferred) ||
            (m->queued && !CheckIO(m->native)))
            return NULL;
        if (m->copy_owner && !io_copies(ctx, m->copy_owner, addr))
        {
            if (m->waiters)
                return NULL;
            replace = m;
            m = NULL;
        }
        else
        {
            if (m->copy_owner)
            {
                /* A stack address can alternate between private and public
                   ports. Secure the destination before retiring the reply. */
                ULONG rp = m68k_read32(ctx, addr + IO_REPLYPORT);
                BOOL own = TRUE;
                if (rp && !m68k_in_mem(ctx, rp, 34))
                    rp = 0;
                struct MsgPort *port = !rp && m->ownport ? m->ownport : io_reply_port(ctx, rp, &own);
                if (!port)
                    return NULL;
                if (m->queued && !io_unlink_reply(m))
                {
                    if (own && port != m->ownport)
                        FreeVec(port);
                    return NULL;
                }
                if (m->ownport && port != m->ownport)
                    FreeVec(m->ownport);
                m->ownport = own ? port : NULL;
                m->native->io_Message.mn_ReplyPort = port;
            }
            else
            {
                if (m->queued)
                {
                    /* Paula needs the result of these two commands. */
                    UWORD previous = m->native->io_Command;
                    if (m->kind == DEV_AUDIO && m->pending &&
                        (previous == ADCMD_ALLOCATE || previous == ADCMD_FREE))
                    {
                        m68k_log(ctx, "audio.device: request reuse refused, %s result pending",
                                 previous == ADCMD_ALLOCATE ? "ADCMD_ALLOCATE" : "ADCMD_FREE");
                        return NULL;
                    }
                    if (!io_unlink_reply(m))
                        return NULL;
                    m->pending = FALSE;
                }
                if (m->kind != DEV_AUDIO || m->retry_reply_port)
                    io_refresh_reply_port(ctx, m);
                if (!m->native->io_Message.mn_ReplyPort &&
                    (m->kind != DEV_AUDIO || m->retry_reply_port))
                {
                    BOOL own;
                    m->retry_reply_port = TRUE;
                    m->ownport = io_reply_port(ctx, 0, &own);
                    m->native->io_Message.mn_ReplyPort = m->ownport;
                }
            }
            if (!m->native->io_Message.mn_ReplyPort)
                return NULL;
            m->queued = FALSE;
            /* A quick command sets no submitter of its own. */
            m->submitter = m->waiters ? FindTask(NULL) : NULL;
            m->result_pending = FALSE;
            io_slot_done(ctx, m);
            return m;
        }
    }
    /* A retry must still refer to the same copy after the lock comes back. */
    if (m && (!io_wait_drained(ctx, m) || m->lost_process_port || m->close_deferred ||
              io_port_held(ctx, m)))
        return NULL;
    /* The program can reuse a collected audio copy for another device. */
    if (m && m68k_read32(ctx, addr + IO_DEVICE) != M68KEmu_FindLibBase(ctx, "audio.device") &&
        io_copy_owner(ctx, addr))
    {
        if (!audio_copy_idle(ctx, m) || !m68k_release_copy(ctx, m))
            return NULL;
        m = NULL;
    }
    if (!m && m68k_in_mem(ctx, addr, IO_UNIT + 4) &&
        m68k_read32(ctx, addr + IO_DEVICE) != M68KEmu_FindLibBase(ctx, "audio.device"))
        return io_new_copy(ctx, addr, replace);
    if (!m68k_in_mem(ctx, addr, IOA_SIZE))
        return NULL;
    ULONG base = m68k_read32(ctx, addr + IO_DEVICE);
    if (!base || base != M68KEmu_FindLibBase(ctx, "audio.device"))
        return NULL;
    struct M68KIoMap *owner = audio_open_owner(ctx, m68k_read16(ctx, addr + IOA_ALLOCKEY),
                                              m ? m->audio_owner : NULL);
    if (!owner)
        return NULL;
    if (m)
    {
        if (m->close_deferred || !CheckIO(m->native) ||
            m->native->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
            return NULL;
        if (owner != m->audio_owner)
        {
            if (!audio_copy_idle(ctx, m) || m->close_deferred)
                return NULL;
            owner = audio_open_owner(ctx, m68k_read16(ctx, addr + IOA_ALLOCKEY),
                                     m->audio_owner);
            if (!owner)
                return NULL;
        }
        if (!audio_copy_reply_port(ctx, m))
            return NULL;
        m->audio_owner = owner;
        m->native->io_Device = owner->native->io_Device;
        m->queued = FALSE;
        m->submitter = m->waiters ? FindTask(NULL) : NULL;
        m->result_pending = FALSE;
        io_slot_done(ctx, m);
        return m;
    }
    if (!replace)
    {
        m = io_free_slot(ctx);
        /* io_free_slot() can release the program lock: look again */
        if (!m || io_find(ctx, addr))
            return NULL;
        owner = audio_open_owner(ctx, m68k_read16(ctx, addr + IOA_ALLOCKEY), NULL);
        if (!owner)
            return NULL;
    }
    struct M68KIoMap fresh = {0};
    fresh.native = AllocVec(sizeof(struct IOAudio) + sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);
    if (!fresh.native)
        return NULL;
    io_init_request(fresh.native, sizeof(struct IOAudio));
    fresh.m68k = addr;
    if (!audio_copy_reply_port(ctx, &fresh))
    {
        FreeVec(fresh.native);
        return NULL;
    }
    if (replace)
    {
        m = replace;
        if (m->queued && !io_unlink_reply(m))
        {
            if (fresh.ownport)
                FreeVec(fresh.ownport);
            FreeVec(fresh.native);
            return NULL;
        }
        io_release(ctx, m);
    }
    *m = fresh;
    m->kind = DEV_AUDIO;
    m->audio_owner = owner;
    m->native->io_Device = owner->native->io_Device;
    return m;
}

/* A completed copy with no final reply to collect can be inspected
   under the program lock, including a quick request still typed NT_MESSAGE. */
static BOOL audio_copy_done(const struct M68KIoMap *m)
{
    return !m->pending && !m->queued && CheckIO(m->native) &&
           m->native->io_Message.mn_Node.ln_Type != NT_REPLYMSG;
}

static IPTR io_refuse_audio(struct M68KEmuContext *ctx, ULONG addr, IPTR before)
{
    if ((addr & 1) || !m68k_in_mem(ctx, addr, IOA_SIZE) ||
        m68k_guest_write_guarded(ctx, addr, IOA_SIZE) || shadow_lookup(ctx, addr))
        return 0;
    ULONG base = m68k_read32(ctx, addr + IO_DEVICE);
    if (!base || base != M68KEmu_FindLibBase(ctx, "audio.device"))
        return 0;
    struct M68KIoMap *m = io_find(ctx, addr);
    if (m)
    {
        /* A waiter, copy-out, or either native message can still own the
           completion. Leave its fields alone while it can still reply. */
        if ((IPTR)m->native != before || !m->audio_owner || !m->draining ||
            m->waiting || m->close_deferred || m->lost_process_port ||
            m->audio_owner->close_deferred || !audio_copy_done(m))
            return 0;
        const struct Message *start = &((struct IOAudio *)m->native)->ioa_WriteMsg;
        if (start->mn_ReplyPort && start->mn_Node.ln_Type != NT_FREEMSG)
            return 0;
    }
    else if (!before)
    {
        BOOL marked = FALSE;

        for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        {
            const struct M68KIoMap *slot = &ctx->ioreqs[i];

            if (!slot->native)
                return 0;
            if (slot->audio_owner && (slot->waiting || slot->draining))
                marked = TRUE;
        }
        if (!marked)
            return 0;
    }
    ctx->mem[addr + IO_ERROR] = (UBYTE)IOERR_UNITBUSY;
    return (IPTR)(LONG)IOERR_UNITBUSY;
}

static struct M68KIoMap *io_submit_async(struct M68KEmuContext *ctx, ULONG addr,
                                         IPTR *result)
{
    struct M68KIoMap *m = io_find(ctx, addr);
    IPTR before = m ? (IPTR)m->native : 0;

    if (m && m->lost_process_port)
    {
        *result = 0;
        return NULL;
    }
    m = io_submit_map(ctx, addr);
    if (!m)
        *result = io_refuse_audio(ctx, addr, before);
    return m;
}

/* Exec DoIO and SendIO replace the entire flags byte. audio.device uses
   the upper bits, so set only the quick bit before calling its vector. */
static void audio_discard_write_msg(struct Message *msg)
{
    struct MsgPort *port = msg->mn_ReplyPort;

    if (!port || msg->mn_Node.ln_Type != NT_REPLYMSG)
        return;
#if defined(__AROSEXEC_SMP__)
    void *KernelBase = OpenResource("kernel.resource");
    (void)KernelBase;   /* used by the KrnSpinLock() and KrnSpinUnLock() macros */
#endif
    Disable();
#if defined(__AROSEXEC_SMP__)
    KrnSpinLock(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
#endif
    Remove(&msg->mn_Node);
    msg->mn_Node.ln_Type = NT_FREEMSG;
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&port->mp_SpinLock);
#endif
    Enable();
}

static BYTE audio_write_prepare(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct IORequest *io = m->native;
    struct Message *msg = &((struct IOAudio *)io)->ioa_WriteMsg;
    ULONG addr = m->m68k, port;
    BOOL own;

    audio_discard_write_msg(msg);
    msg->mn_ReplyPort = NULL;
    msg->mn_Node.ln_Type = 0;
    if (io->io_Command != CMD_WRITE || !(io->io_Flags & ADIOF_WRITEMESSAGE))
        return 0;
    if (!m68k_in_mem(ctx, addr, IOA_SIZE))
        return IOERR_BADLENGTH;

    port = m68k_read32(ctx, addr + IOA_WRITEMSG + IO_REPLYPORT);
    if (port)
    {
        if (!m68k_in_mem(ctx, port, 34))
            return IOERR_BADADDRESS;
        msg->mn_ReplyPort = m68k_port_twin(ctx, port, &own);
        if (!msg->mn_ReplyPort)
            return IOERR_OPENFAIL;
    }
    msg->mn_Length = sizeof(*msg);
    msg->mn_Node.ln_Type = NT_MESSAGE;
    ctx->mem[addr + IOA_WRITEMSG + IO_MSGTYPE] = NT_MESSAGE;
    return 0;
}

static void audio_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    struct IORequest *io = m->native;
    ULONG addr = m->m68k;

    io->io_Flags = flags;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    m->pending = TRUE;
    m->queued = TRUE;
    m->submitter = FindTask(NULL);
    io->io_Error = audio_write_prepare(ctx, m);
    if (!io->io_Error)
    {
        BeginIO(io);
        audio_mirror_unported_start(ctx, m);
    }
    else if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);
    ctx->mem[addr + IO_FLAGS] = io->io_Flags;
    ctx->mem[addr + IO_MSGTYPE] = io->io_Message.mn_Node.ln_Type;
    if (io->io_Flags & IOF_QUICK)
    {
        m->queued = FALSE;
        m68k_ioreq_out(ctx, io);
        if (m->native == io && m->m68k == addr)
        {
            io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
            if (!m->waiters)
                m->submitter = NULL;
            io_slot_done(ctx, m);
        }
    }
}

/* A non-quick refusal posts a real reply. */
static void io_refuse(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags, BYTE error)
{
    struct IORequest *io = m->native;

    m->refused = TRUE;
    if (m->kind != DEV_TIMER && m->kind != DEV_AUDIO)
        ((struct IOStdReq *)io)->io_Data = NULL;
    io->io_Error = error;
    io->io_Flags = flags;
    io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    if (!(flags & IOF_QUICK))
    {
        m->queued = TRUE;
        m->submitter = FindTask(NULL);
        ReplyMsg(&io->io_Message);
    }
    m68k_ioreq_out(ctx, io);
}

/* Use the open binding, since command numbers overlap and the program can
   change io_Device. */
static BOOL io_prepare(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    struct IORequest *io = m->native;
    UWORD cmd = m68k_read16(ctx, m->m68k + IO_COMMAND);
    BYTE error = IOERR_NOCMD;

    /* Port refresh used the old pending mark. Only dispatch can set it again. */
    m->pending = FALSE;
    io->io_Command = cmd;
    /* No conversion for native query results, triggers, geometry or event reads. */
    m->refused = cmd == NSCMD_DEVICEQUERY ||
                 (m->kind == DEV_GAMEPORT &&
                  (cmd == GPD_READEVENT || cmd == GPD_ASKTRIGGER || cmd == GPD_SETTRIGGER)) ||
                 (m->kind == DEV_CLIPBOARD &&
                  (cmd == CBD_CHANGEHOOK || cmd == CBD_POST)) ||
                 (m->kind == DEV_TRACKDISK &&
                  (cmd == TD_GETGEOMETRY || cmd == TD_ADDCHANGEINT || cmd == TD_REMCHANGEINT ||
                   /* The driver reads an IOExtTD beyond this request. */
                   (cmd & TDF_EXTCOM) ||
                   (cmd == TD_REMOVE && m68k_read32(ctx, m->m68k + IO_DATA)))) ||
                 /* The events would be read with native fields. */
                 (m->kind == DEV_INPUT && cmd == IND_ADDEVENT) ||
                 (m->kind == DEV_KEYBOARD &&
                  (cmd == KBD_READEVENT || cmd == KBD_ADDRESETHANDLER || cmd == KBD_REMRESETHANDLER ||
                   cmd == KBD_RESETHANDLERDONE));
    /* A native KeyMap holds native pointers. Queries would hand them to
       the program, and a default set from program memory outlives it. */
    if (m->kind == DEV_CONSOLE &&
        (cmd == CD_ASKKEYMAP || cmd == CD_ASKDEFAULTKEYMAP ||
         cmd == CD_SETKEYMAP || cmd == CD_SETDEFAULTKEYMAP))
    {
        m->refused = TRUE;
        error = IOERR_BADLENGTH;
    }
    /* A previous repeat interval may have bound only a timerequest. */
    if (m->kind == DEV_INPUT && cmd == IND_WRITEEVENT)
    {
        UWORD size = m68k_read16(ctx, m->m68k + IO_MSGLENGTH);
        if (!m68k_in_mem(ctx, m->m68k, IO_OFFSET + 4) ||
            (m->copy_owner && size && size < IO_OFFSET + 4))
        {
            m->refused = TRUE;
            error = IOERR_BADLENGTH;
        }
    }
    if (m->kind == DEV_CLIPBOARD)
    {
        struct IOClipReq *clip = (struct IOClipReq *)io;
        if (clip_id_fits(ctx, m->m68k))
        {
            if (!m->refused)
            {
                clip->io_ClipID = (LONG)m68k_read32(ctx, m->m68k + IO_CLIPID);
                m->private_clip = FALSE;
            }
        }
        else
        {
            /* Keep a live ID across chunks and CMD_UPDATE. A query would
               replace it with an ID the program cannot see or reset. An
               ID left by a full request at this address is not its own. */
            if (!m->private_clip || clip->io_ClipID == -1)
                clip->io_ClipID = 0;
            m->private_clip = TRUE;
            if (cmd == CBD_CURRENTREADID || cmd == CBD_CURRENTWRITEID)
            {
                m->refused = TRUE;
                error = IOERR_BADLENGTH;
            }
        }
    }
    if (!m->refused)
    {
        if (io_in(ctx, m))
            return TRUE;
        error = IOERR_BADLENGTH;
    }
    io_refuse(ctx, m, flags, error);
    return FALSE;
}

/* Native clipboard commands can wait for the unit, which another task of
   this program may hold until its next command. Mark the slot and let go
   of the program lock, so that task can run. The reply can be collected
   before this returns: TRUE while it is still outstanding here. */
static BOOL clip_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct IORequest *io = m->native;
    const ULONG addr = m->m68k;

    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    m->draining = TRUE;
    m68k_gil_release(ctx);
    BeginIO(io);
    m68k_gil_obtain(ctx);
    if (m->native != io || m->m68k != addr)
        return FALSE;
    m->draining = FALSE;
    return m->queued;
}

/* ── the m68k device base: BeginIO/AbortIO and timer.device functions ── */
static IPTR dev_BeginIO(struct M68KEmuContext *ctx, void *cpu)
{
    IPTR failure = 0;
    struct M68KIoMap *m = io_submit_async(ctx, M68KEmu_GetA(cpu, 1), &failure);
    if (!m) return failure;
    if (!io_prepare(ctx, m, ctx->mem[m->m68k + IO_FLAGS]))
        return 0;
    if (m->kind == DEV_AUDIO)
    {
        audio_begin(ctx, m, m->native->io_Flags);
        return 0;
    }
    if (input_request(ctx, m, m->native->io_Flags))
        return 0;
    m->pending = TRUE;
    m->queued = TRUE;
    m->submitter = FindTask(NULL);
    if (m->kind != DEV_CLIPBOARD)
        BeginIO(m->native);
    else if (!clip_begin(ctx, m))
        return 0;
    if (m->native->io_Flags & IOF_QUICK)
    {
        m->queued = FALSE;
        if (!m->waiters)
            m->submitter = NULL;
        m68k_ioreq_out(ctx, m->native);
        if (m->kind != DEV_TIMER)
            m->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        io_slot_done(ctx, m);
    }
    else
    {
        /* The device clears the quick bit of a request it keeps. */
        ctx->mem[m->m68k + IO_FLAGS] = m->native->io_Flags;
        if (m->kind == DEV_CONSOLE && m->native->io_Command == CMD_WRITE)
            m68k_console_unit_out(ctx, m);
    }
    return 0;
}

static IPTR dev_AbortIO(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KIoMap *m = io_find(ctx, M68KEmu_GetA(cpu, 1));
    /* only a request in flight: aborting an idle one is a no-op on AmigaOS;
       timer.device encodes UNIT_MICROHZ (0) as io_Unit == NULL */
    if (m && m->pending && (m->kind == DEV_AUDIO || m->kind == DEV_TIMER || m->native->io_Unit) &&
        !CheckIO(m->native))
        AbortIO(m->native);
    return 0;
}

static struct Device *timer_base(struct M68KEmuContext *ctx)
{
    ULONG i;
    for (i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].native && ctx->ioreqs[i].kind == DEV_TIMER)
            return ctx->ioreqs[i].native->io_Device;
    return NULL;
}

static void tv_get(struct M68KEmuContext *ctx, ULONG a, struct timeval *tv)
{
    tv->tv_secs = m68k_read32(ctx, a);
    tv->tv_micro = m68k_read32(ctx, a + 4);
}

static void tv_put(struct M68KEmuContext *ctx, ULONG a, struct timeval *tv)
{
    m68k_write32(ctx, a, tv->tv_secs);
    m68k_write32(ctx, a + 4, tv->tv_micro);
}

static IPTR tm_AddTime(struct M68KEmuContext *ctx, void *cpu)
{
    struct Device *TimerBase = timer_base(ctx);
    struct timeval d, s;
    if (!TimerBase) return 0;
    tv_get(ctx, M68KEmu_GetA(cpu, 0), &d); tv_get(ctx, M68KEmu_GetA(cpu, 1), &s);
    AddTime(&d, &s);
    tv_put(ctx, M68KEmu_GetA(cpu, 0), &d);
    return 0;
}

static IPTR tm_SubTime(struct M68KEmuContext *ctx, void *cpu)
{
    struct Device *TimerBase = timer_base(ctx);
    struct timeval d, s;
    if (!TimerBase) return 0;
    tv_get(ctx, M68KEmu_GetA(cpu, 0), &d); tv_get(ctx, M68KEmu_GetA(cpu, 1), &s);
    SubTime(&d, &s);
    tv_put(ctx, M68KEmu_GetA(cpu, 0), &d);
    return 0;
}

static IPTR tm_CmpTime(struct M68KEmuContext *ctx, void *cpu)
{
    struct Device *TimerBase = timer_base(ctx);
    struct timeval d, s;
    if (!TimerBase) return 0;
    tv_get(ctx, M68KEmu_GetA(cpu, 0), &d); tv_get(ctx, M68KEmu_GetA(cpu, 1), &s);
    return (IPTR)(ULONG)CmpTime(&d, &s);
}

static IPTR tm_ReadEClock(struct M68KEmuContext *ctx, void *cpu)
{
    struct Device *TimerBase = timer_base(ctx);
    struct EClockVal ev;
    ULONG f, a = M68KEmu_GetA(cpu, 0);
    if (!TimerBase) return 0;
    f = ReadEClock(&ev);
    if (a) { m68k_write32(ctx, a, ev.ev_hi); m68k_write32(ctx, a + 4, ev.ev_lo); }
    return f;
}

static IPTR tm_GetSysTime(struct M68KEmuContext *ctx, void *cpu)
{
    struct Device *TimerBase = timer_base(ctx);
    struct timeval tv;
    if (!TimerBase) return 0;
    GetSysTime(&tv);
    tv_put(ctx, M68KEmu_GetA(cpu, 0), &tv);
    return 0;
}

static struct Device *console_base(struct M68KEmuContext *ctx)
{
    ULONG i;
    for (i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].native && ctx->ioreqs[i].kind == DEV_CONSOLE)
            return ctx->ioreqs[i].native->io_Device;
    return NULL;
}

/* m68k InputEvent: ie_Class 4, ie_SubClass 5, ie_Code 6, ie_Qualifier 8,
   ie_position 10 (dead-key bytes for RAWKEY) */
static IPTR con_RawKeyConvert(struct M68KEmuContext *ctx, void *cpu)
{
    struct Device *ConsoleDevice = console_base(ctx);
    struct InputEvent ie = { 0 };
    ULONG mie = M68KEmu_GetA(cpu, 0), mbuf = M68KEmu_GetA(cpu, 1);
    LONG len = (LONG)M68KEmu_GetD(cpu, 1);

    if (!ConsoleDevice || !m68k_in_mem(ctx, mie, 14) || len < 0 || !m68k_in_mem(ctx, mbuf, (ULONG)len))
        return (IPTR)-1;
    ie.ie_Class     = ctx->mem[mie + 4];
    ie.ie_SubClass  = ctx->mem[mie + 5];
    ie.ie_Code      = m68k_read16(ctx, mie + 6);
    ie.ie_Qualifier = m68k_read16(ctx, mie + 8);
    CopyMem(ctx->mem + mie + 10, &ie.ie_position, 4);
    /* an m68k KeyMap has a different layout: use the default one */
    return (IPTR)RawKeyConvert(&ie, (STRPTR)(ctx->mem + mbuf), len, NULL);
}

static const struct M68KThunkEntry dev_std_tab[] = {
    { 30, dev_BeginIO }, { 36, dev_AbortIO },
};
static const struct M68KThunkEntry dev_timer_tab[] = {
    { 30, dev_BeginIO }, { 36, dev_AbortIO },
    { 42, tm_AddTime }, { 48, tm_SubTime }, { 54, tm_CmpTime },
    { 60, tm_ReadEClock }, { 66, tm_GetSysTime },
};
static const struct M68KThunkEntry dev_console_tab[] = {
    { 30, dev_BeginIO }, { 36, dev_AbortIO }, { 48, con_RawKeyConvert },
};

/* exec -444: OpenDevice(A0=name, D0=unit, A1=ioRequest, D1=flags) -> D0 error */
IPTR m68k_OpenDevice(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mname = M68KEmu_GetA(cpu, 0), mio = M68KEmu_GetA(cpu, 1);
    const char *name = mname ? (const char *)m68k_to_host(ctx, mname) : NULL;
    struct MsgPort *port;
    struct M68KIoMap *slot;
    struct IORequest *io;
    ULONG i, kind, size, devbase, mport;
    const ULONG unit = M68KEmu_GetD(cpu, 0);
    ULONG mw = 0;
    APTR window = NULL;
    BOOL own;
    BYTE err;

    if (!name || !mio || !m68k_in_mem(ctx, mio, 32))
    {
        err = IOERR_OPENFAIL;
        goto fail;
    }
    for (i = 0; known_devices[i].name && strcmp(known_devices[i].name, name); i++)
        ;
    if (!known_devices[i].name)
    {
        m68k_log(ctx, "%s: %s is not supported for 68k programs yet",
                 ctx->program_name[0] ? ctx->program_name : "68k program", name);
        err = IOERR_OPENFAIL;
        goto fail;
    }
    /* Keep the native name paired with its kind across a slot wait. */
    name = known_devices[i].name;
    kind = known_devices[i].kind;
    size = kind == DEV_TIMER ? sizeof(struct timerequest)
         : kind == DEV_CLIPBOARD ? sizeof(struct IOClipReq)
         : kind == DEV_AUDIO ? sizeof(struct IOAudio) : sizeof(struct IOStdReq);
    slot = io_open_slot(ctx, mio);
    if (!slot)
    {
        err = IOERR_OPENFAIL;
        goto fail;
    }

    /* io_open_slot can drop the program lock. Only afterwards look up
       a window this program has a copy of. Unit -1 needs no payload. */
    if (kind == DEV_CONSOLE && unit != (ULONG)-1)
    {
        mw = m68k_in_mem(ctx, mio, IO_DATA + 4) ? m68k_read32(ctx, mio + IO_DATA) : 0;
        if (mw && mw != (ULONG)-1)
            window = m68k_windowptr_in(ctx, mw);
        if (!window)
        {
            m68k_log(ctx, "%s: console.device needs a registered Window",
                     ctx->program_name[0] ? ctx->program_name : "68k program");
            err = IOERR_OPENFAIL;
            goto fail;
        }
    }

    io = AllocVec(size + sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);
    if (!io)
    {
        err = IOERR_OPENFAIL;
        goto fail;
    }
    io_init_request(io, size);

    /* A program may store mn_ReplyPort only after the device is open: the
       field can still hold whatever was in that memory before. A value that
       is not a port in the program's memory is not followed. */
    mport = m68k_read32(ctx, mio + IO_REPLYPORT);
    slot->retry_reply_port = mport && !m68k_in_mem(ctx, mport, 34);
    port = io_reply_port(ctx, slot->retry_reply_port ? 0 : mport, &own);
    if (!port)
    {
        FreeVec(io);
        err = IOERR_OPENFAIL;
        goto fail;
    }
    slot->ownport = own ? port : NULL;
    if (!own)
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    io->io_Message.mn_ReplyPort = port;
    slot->m68k = mio;
    slot->native = io;
    slot->kind = kind;
    slot->refused = FALSE;
    slot->pending = FALSE;
    slot->queued = FALSE;
    slot->result_pending = FALSE;
    slot->waiting = FALSE;
    slot->draining = FALSE;
    slot->close_deferred = FALSE;
    slot->lost_process_port = FALSE;
    slot->submitter = NULL;
    slot->departed = NULL;
    slot->audio_owner = NULL;
    slot->copy_owner = NULL;
    slot->console_window = window;
    slot->console_window_addr = mw;
    slot->open_unit = kind == DEV_CONSOLE && !window ? (ULONG)-1 : 0;
    /* These opens need no command payload. A program can already have
       filled in a hook, interrupt or post port for its first submission. */
    if (kind == DEV_CONSOLE || kind == DEV_CLIPBOARD || kind == DEV_TRACKDISK ||
        kind == DEV_KEYBOARD || kind == DEV_GAMEPORT || kind == DEV_INPUT)
    {
        io->io_Flags = ctx->mem[mio + IO_FLAGS];
        if (kind == DEV_CONSOLE)
            ((struct IOStdReq *)io)->io_Data = window;
        else if (kind == DEV_INPUT)
            io->io_Command = m68k_read16(ctx, mio + IO_COMMAND);
    }
    else
    {
        io->io_Command = m68k_read16(ctx, mio + IO_COMMAND);
        io_in(ctx, slot);
    }

    if (own)
        io_port_task(port, FindTask(NULL));
    err = OpenDevice((CONST_STRPTR)name, unit, io, M68KEmu_GetD(cpu, 1));
    if (!err && window && !m68k_console_unit_create(ctx, slot))
    {
        CloseDevice(io);
        err = IOERR_OPENFAIL;
    }
    if (!err && kind != DEV_CONSOLE && kind != DEV_AUDIO)
    {
        /* Copies name their open by this handle. Without one the unit
           would look like the null unit of another open. */
        slot->open_unit = m68k_bptr_out(ctx, (BPTR)io->io_Unit);
        if (io->io_Unit && !slot->open_unit)
        {
            CloseDevice(io);
            err = IOERR_OPENFAIL;
        }
    }
    if (own)
        io_port_task(port, NULL);
    if (err)
    {
        memset(slot, 0, sizeof(*slot));
        FreeVec(io);
        if (own) FreeVec(port);
        goto fail;
    }
    /* the program calls the device through io_Device: an m68k base with thunks */
    devbase = M68KEmu_FindLibBase(ctx, name);
    if (!devbase)
        devbase = M68KEmu_SetupDeviceOrResource(ctx, name, 16,
                    (kind == DEV_TIMER) ? dev_timer_tab :
                    (kind == DEV_CONSOLE) ? dev_console_tab : dev_std_tab,
                    (kind == DEV_TIMER) ? 7 : (kind == DEV_CONSOLE) ? 3 : 2);
    if (devbase && io->io_Device)
    {
        m68k_write16(ctx, devbase + M68K_LIB_VERSION,  io->io_Device->dd_Library.lib_Version);
        m68k_write16(ctx, devbase + M68K_LIB_REVISION, io->io_Device->dd_Library.lib_Revision);
    }
    if (kind == DEV_AUDIO)
    {
        io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        ctx->mem[mio + IO_MSGTYPE] = NT_FREEMSG;
    }
    slot->open_device = devbase;
    if (kind == DEV_AUDIO)
        slot->open_unit = (ULONG)(IPTR)io->io_Unit;
    m68k_write32(ctx, mio + IO_DEVICE, slot->open_device);
    m68k_write32(ctx, mio + IO_UNIT, slot->open_unit);
    if (kind == DEV_AUDIO)
    {
        m68k_write16(ctx, mio + IOA_ALLOCKEY, (UWORD)((struct IOAudio *)io)->ioa_AllocKey);
        if (io->io_Unit)
            m68k_paula_attach(ctx, io);
    }
    ctx->mem[mio + IO_ERROR] = 0;
    return 0;

fail:
    if (m68k_in_mem(ctx, mio, 32) && !io_find(ctx, mio))
    {
        m68k_write32(ctx, mio + IO_DEVICE, 0);
        m68k_write32(ctx, mio + IO_UNIT, 0);
        ctx->mem[mio + IO_ERROR] = (UBYTE)err;
    }
    return (IPTR)(LONG)err;
}

static BOOL io_port_wakes_me(const struct MsgPort *rp)
{
    return rp && (rp->mp_Flags & PF_ACTION) == PA_SIGNAL && rp->mp_SigTask == FindTask(NULL);
}

static BOOL io_wait_polls(struct M68KIoMap *m)
{
    struct MsgPort *rp = m->native->io_Message.mn_ReplyPort;

    return m->ownport || (rp && ((rp->mp_Flags & PF_ACTION) == PA_IGNORE ||
                                rp->mp_SigTask != FindTask(NULL)));
}

/* Wait for completion, as Exec does, but leave the reply on its port. The
   caller collects it with WaitIO() after it has the program lock again.
   Exec does not see that a peer's GetMsg took the reply in between. */
static void io_wait_done(struct M68KIoMap *m, ULONG addr, struct IORequest *io)
{
    while (m->m68k == addr && m->native == io && !CheckIO(io))
    {
        /* A Process can end and take the port away after that test. Without
           a port, or on one that signals nobody, no signal comes. */
        const struct MsgPort *port = io->io_Message.mn_ReplyPort;
        if (port && (port->mp_Flags & PF_ACTION) == PA_SIGNAL)
            Wait(1UL << port->mp_SigBit);
        else
            Delay(1);
    }
}

static BOOL io_in_flight(struct M68KIoMap *m)
{
    return m->kind != DEV_AUDIO && m->kind != DEV_TIMER && !CheckIO(m->native);
}

/* Collect a completed request, with the program lock held. DOS may have
   reclaimed the reply port of a departed Process, so leave that one alone.
   *mine turns FALSE if a peer collected the reply: the caller must not
   touch the request or a command that the program has sent since. It must
   not test again either, because the device can reply meanwhile.
   Nobody waits here for a handler control, so that is always a new one. */
static BYTE io_collect(struct M68KIoMap *m, ULONG addr, struct IORequest *io, BOOL *mine)
{
    *mine = m->m68k == addr && m->native == io && !io_in_flight(m) && !input_handler_command(m);
    if (!*mine)
        return IOERR_NOCMD;
    if (m->lost_process_port)
        return io->io_Error;
    /* The caller marks an audio request after it has copied out the type. */
    if (m->kind == DEV_AUDIO)
        return WaitIO(io);
    /* AbortIO() of timer.device can wait for ever if a replied request does
       not keep its reply type. The queue mark tells if it is on the port. */
    if (m->kind == DEV_TIMER)
        return m->queued ? WaitIO(io) : io->io_Error;
    /* A peer has collected the reply and copied the result out. The program
       can already have prepared the request again. */
    if (io->io_Message.mn_Node.ln_Type == NT_FREEMSG && !m->pending && !m->result_pending)
    {
        m->waiting = FALSE;
        *mine = FALSE;
        return io->io_Error;
    }
    /* Tell another waiter that the node is off the port. Leave any other
       type alone: the device can still be inside a quick BeginIO(). */
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
    {
        WaitIO(io);
        io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    }
    return io->io_Error;
}

/* Keep the request and its buffer alive through cancellation and reply
   collection. Returns with the program lock held. */
static BYTE io_wait_cancel(struct M68KEmuContext *ctx, struct M68KIoMap *m,
                           ULONG addr, struct IORequest *io, BOOL *mine)
{
    /* Same eligibility as Exec AbortIO, including timer.device unit zero. */
    if (m->pending && (m->kind == DEV_AUDIO || m->kind == DEV_TIMER || io->io_Unit) &&
        !CheckIO(io))
    {
        m68k_gil_obtain(ctx);
        if (m->m68k != addr || m->native != io)
            goto collect;
        m68k_gil_release(ctx);
        if (!CheckIO(io))
            AbortIO(io);
        m68k_gil_obtain(ctx);
        m68k_gil_release_wait(ctx);
    }
    for (unsigned ticks = 0; ticks < EXEC_REMOVE_WAIT_TICKS; ticks++)
    {
        if (m->m68k != addr || m->native != io || CheckIO(io))
        {
            m68k_gil_obtain(ctx);
            goto collect;
        }
        Delay(1);
    }
    m68k_gil_obtain(ctx);
    if (m->m68k == addr && m->native == io && !CheckIO(io))
    {
        /* Let the remover return, but keep the binding until collection. */
        m68k_exec_detach(ctx, FindTask(NULL));
        m68k_gil_release_wait(ctx);
        while (m->m68k == addr && m->native == io && !CheckIO(io))
            Delay(1);
        m68k_gil_obtain(ctx);
    }
collect:
    return io_collect(m, addr, io, mine);
}

/* A program caller holds the lock on entry and return. A close passes
   NULL to collect an already completed reply without polling or cancellation. */
static BYTE io_wait(struct M68KEmuContext *ctx, struct M68KIoMap *m, ULONG addr, BOOL *mine)
{
    const BOOL *stop = NULL;
    struct IORequest *io = m->native;

again:
    if (m->m68k != addr || m->native != io)
    {
        *mine = FALSE;
        return IOERR_NOCMD;
    }
    if (ctx)
    {
        stop = m68k_task_stop_flag(ctx);
        if (stop && io_wait_polls(m))
            m68k_gil_release_wait(ctx);
        else
            m68k_gil_release(ctx);
    }

    /* A disarmed reply port can receive a reply without waking this task. */
    if (ctx && m->m68k == addr && m->native == io && io_wait_polls(m))
        while (m->m68k == addr && m->native == io)
        {
            if (stop && __atomic_load_n(stop, __ATOMIC_RELAXED))
                return io_wait_cancel(ctx, m, addr, io, mine);
            if (CheckIO(io))
                break;
            Delay(1);
        }
    if (ctx)
    {
        io_wait_done(m, addr, io);
        m68k_gil_obtain(ctx);
        /* Another task's DoIO() looks complete until the device clears the
           quick flag. Its waiting mark tells it from a new SendIO(). */
        if (m->native == io && m->m68k == addr && m->waiting && !m->lost_process_port && io_in_flight(m))
            goto again;
    }
    return io_collect(m, addr, io, mine);
}

static BOOL audio_drain(struct M68KIoMap *m, BOOL teardown)
{
    struct IORequest *io = m->native;
    BOOL mine;

    if (m->lost_process_port)
        return FALSE;
    if (!CheckIO(io))
        AbortIO(io);
    if (teardown)
        for (ULONG tick = 0; tick < IO_DRAIN_TICKS && !CheckIO(io); tick++)
            Delay(1);
    if (!CheckIO(io))
        return FALSE;
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        io_wait(NULL, m, m->m68k, &mine);
    m->queued = FALSE;
    m->submitter = NULL;
    audio_discard_write_msg(&((struct IOAudio *)io)->ioa_WriteMsg);
    return TRUE;
}

BOOL m68k_release_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    struct IORequest *io = m->native;

    if (m->waiters)
        return FALSE;
    if (io && m->copy_owner)
    {
        if (m->waiting || m->draining || m->lost_process_port || !CheckIO(io))
            return FALSE;
        if (m->queued && !io_unlink_reply(m))
            return FALSE;
        io_release(ctx, m);
        return TRUE;
    }

    if (!io || !m->audio_owner || m->lost_process_port || !io_wait_drained(ctx, m) ||
        m->waiters || !CheckIO(io))
        return FALSE;
    ULONG addr = m->m68k;
    m->draining = TRUE;
    if (m68k_paula_holder(ctx, io))
        m68k_paula_free(ctx);
    if (m->native != io || m->m68k != addr)
        return FALSE;
    m->draining = FALSE;
    if (m68k_task_removed(ctx) || !m->audio_owner || m->waiters || m->waiting || !CheckIO(io))
        return FALSE;
    if (!audio_drain(m, FALSE))
        return FALSE;
    io_release(ctx, m);
    return TRUE;
}

static BOOL audio_close_finish(struct M68KEmuContext *ctx, struct M68KIoMap *m, BOOL teardown)
{
    if (!audio_drain(m, teardown))
        return FALSE;
    if (!m->audio_owner)
    {
        struct IORequest *io = m->native;
        struct MsgPort *temporary = NULL;

        /* Native close can issue ADCMD_FREE and wait on the request. */
        if (!io_port_wakes_me(io->io_Message.mn_ReplyPort))
        {
            BOOL own;

            if (!m->ownport)
                temporary = io_reply_port(ctx, 0, &own);
            if (!m->ownport && !temporary)
                return FALSE;
            io->io_Message.mn_ReplyPort = temporary ? temporary : m->ownport;
            io_port_task(io->io_Message.mn_ReplyPort, FindTask(NULL));
        }
        CloseDevice(io);
        if (temporary)
            FreeVec(temporary);
    }
    io_release(ctx, m);
    return TRUE;
}

static BOOL audio_copy_is_bound(const struct M68KEmuContext *ctx,
                                 const struct M68KIoMap *owner, BOOL marked_only)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        const struct M68KIoMap *copy = &ctx->ioreqs[i];

        if (copy->native && copy->audio_owner == owner &&
            (!marked_only || copy->waiters || copy->waiting || copy->draining || copy->lost_process_port))
            return TRUE;
    }
    return FALSE;
}

static void audio_close(struct M68KEmuContext *ctx, struct M68KIoMap *m, BOOL teardown)
{
    struct IORequest *io = m->native;
    ULONG addr = m->m68k;

    m->close_deferred = TRUE;
    if (m->waiters || m->waiting || m->draining || m->lost_process_port ||
        (!m->audio_owner && audio_copy_is_bound(ctx, m, TRUE)))
        return;

    m->draining = TRUE;
    if (m68k_paula_holder(ctx, io))
        m68k_paula_free(ctx);
    if (m->native != io || m->m68k != addr)
        return;
    if (m68k_task_removed(ctx))
        goto defer;

    if (!m->waiters && !m->waiting && !m->lost_process_port && !m->audio_owner)
        for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        {
            struct M68KIoMap *copy = &ctx->ioreqs[i];

            if (copy->native && copy->audio_owner == m)
            {
                audio_close(ctx, copy, teardown);
                if (m->native != io || m->m68k != addr)
                    return;
                if (m68k_task_removed(ctx))
                    goto defer;
            }
        }

    /* A holder check or a child close can release the program lock. */
    if (!m->waiters && !m->waiting && !m->lost_process_port &&
        (m->audio_owner || !audio_copy_is_bound(ctx, m, FALSE)) &&
        audio_close_finish(ctx, m, teardown))
        return;
defer:
    m->draining = FALSE;
}

void m68k_audio_cleanup(struct M68KEmuContext *ctx)
{
    m68k_paula_free(ctx);
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (m->native && m->kind == DEV_AUDIO && !m->audio_owner)
            audio_close(ctx, m, TRUE);
    }
}

static BOOL port_targets_other(const struct MsgPort *rp, struct Task *task,
                               struct MsgPort *proc_port)
{
    return rp && rp != proc_port && (rp->mp_Flags & PF_ACTION) == PA_SIGNAL &&
           rp->mp_SigTask && rp->mp_SigTask != task;
}

/* Automatic cleanup cannot tell whether a native consumer has taken a
   handler reply. Leave even a possible reply and its port intact. */
static BOOL input_reply_may_be_linked(const struct M68KIoMap *m)
{
    return input_handler_command(m) && m->native->io_Message.mn_Node.ln_Type == NT_REPLYMSG;
}

static void io_disarm_reply_ports(struct IORequest *io, UBYTE kind,
                                  struct Task *task, struct MsgPort *proc_port)
{
    struct MsgPort *rp = io->io_Message.mn_ReplyPort;

    if (rp && rp != proc_port && (rp->mp_Flags & PF_ACTION) == PA_SIGNAL &&
        task && rp->mp_SigTask == task)
        io_port_task(rp, NULL);
    if (kind == DEV_AUDIO)
    {
        struct MsgPort *wrp = ((struct IOAudio *)io)->ioa_WriteMsg.mn_ReplyPort;
        if (wrp && wrp != proc_port && (wrp->mp_Flags & PF_ACTION) == PA_SIGNAL &&
            task && wrp->mp_SigTask == task)
            io_port_task(wrp, NULL);
    }
}

/* Abort when the device can handle it, then poll for completion. At task
   exit the program lock is released around the native calls and polling,
   and the slot stays marked. Recheck its identity and whether a peer has
   collected it before touching the request again. On timeout, leave it
   allocated and disarm only eligible reply ports outside the Process. */
static BOOL io_drain_bounded(struct M68KEmuContext *ctx, struct M68KIoMap *m,
                             struct Task *task, struct MsgPort *proc_port,
                             BOOL release_gil, ULONG *ticks_used)
{
    struct IORequest *io = m->native;
    const struct M68KIoMap *owner = m->copy_owner;
    ULONG addr = m->m68k, local_ticks = 0;
    ULONG *tp = ticks_used ? ticks_used : &local_ticks;
    UBYTE kind = m->kind;
    BOOL has_unit = (kind == DEV_AUDIO || kind == DEV_TIMER || io->io_Unit != NULL);
    BOOL process_reply = proc_port &&
        (io->io_Message.mn_ReplyPort == proc_port ||
         (kind == DEV_AUDIO && ((struct IOAudio *)io)->ioa_WriteMsg.mn_ReplyPort == proc_port));

    m->draining = TRUE;
    if (kind == DEV_AUDIO && m68k_paula_holder(ctx, io))
        m68k_paula_free(ctx);
    if (m->native != io || m->m68k != addr)
        return TRUE;
    if (m->lost_process_port || m->waiters || m->waiting || !m->queued ||
        (task && !process_reply && m->submitter != task))
    {
        m->draining = FALSE;
        return !m->waiters && !m->waiting && !m->lost_process_port;
    }
    if (release_gil)
        m68k_gil_release(ctx);

    BOOL done = CheckIO(io) != NULL;
    if (!done && has_unit)
        AbortIO(io);
    while (!done && *tp < IO_DRAIN_TICKS)
    {
        done = CheckIO(io) != NULL;
        if (!done)
        {
            (*tp)++;
            Delay(1);
        }
    }
    if (!done)
        done = CheckIO(io) != NULL;

    if (release_gil)
        m68k_gil_obtain(ctx);

    if (m->native == io && m->m68k == addr)
    {
        m->draining = FALSE;
        /* A peer closed the open and moved this copy to an equal one,
           which now owns the reply. */
        if (!task && m->copy_owner != owner)
            return FALSE;
        if (m->waiters || m->waiting || !m->queued ||
            (task && !process_reply && m->submitter != task))
            return !m->waiters && !m->waiting;
        if (m->lost_process_port || input_reply_may_be_linked(m))
            return FALSE;
        if (!done && CheckIO(io) != NULL)
            done = TRUE;
        if (done)
        {
            if (kind == DEV_AUDIO && process_reply)
            {
                struct Message *start = &((struct IOAudio *)io)->ioa_WriteMsg;

                if (start->mn_ReplyPort == proc_port)
                {
                    audio_discard_write_msg(start);
                    start->mn_ReplyPort = NULL;
                }
                if (port_targets_other(io->io_Message.mn_ReplyPort, task, proc_port))
                    return TRUE;
            }
            if (kind != DEV_AUDIO)
            {
                if (!io_unlink_reply(m))
                    return FALSE;
            }
            else if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
                WaitIO(io);
            io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
            if (proc_port && io->io_Message.mn_ReplyPort == proc_port)
                io->io_Message.mn_ReplyPort = NULL;
            if (kind == DEV_AUDIO)
            {
                struct IOAudio *audio = (struct IOAudio *)io;

                if (!port_targets_other(audio->ioa_WriteMsg.mn_ReplyPort, task, proc_port))
                    audio_discard_write_msg(&audio->ioa_WriteMsg);
                if (release_gil && m68k_in_mem(ctx, addr, IOA_SIZE))
                {
                    ctx->mem[addr + IO_ERROR] = (UBYTE)io->io_Error;
                    ctx->mem[addr + IO_FLAGS] = io->io_Flags;
                    ctx->mem[addr + IO_MSGTYPE] = NT_FREEMSG;
                    audio_mirror_unported_start(ctx, m);
                    m68k_write32(ctx, addr + IO_UNIT, (ULONG)(IPTR)io->io_Unit);
                    m68k_write16(ctx, addr + IOA_ALLOCKEY, audio->ioa_AllocKey);
                    m68k_write32(ctx, addr + IOA_LENGTH, audio->ioa_Length);
                    if (io->io_Command == CMD_READ)
                        m68k_write32(ctx, addr + IOA_DATA, m68k_ioreq_of(ctx, audio->ioa_Data));
                }
            }
            else if (task)
            {
                /* A refusal or a polled reply was already published. */
                m->result_pending = m->pending;
            }
            else if (release_gil && (!m->copy_owner || m->pending || m->result_pending))
            {
                m68k_ioreq_out(ctx, io);
                if (m68k_in_mem(ctx, addr, IO_MSGTYPE + 1))
                    ctx->mem[addr + IO_MSGTYPE] = NT_FREEMSG;
            }
            m->pending = FALSE;
            m->queued = FALSE;
            m->submitter = NULL;
            io_slot_done(ctx, m);
        }
        else if (task)
        {
            io_disarm_reply_ports(io, kind, task, proc_port);
            m->submitter = NULL;
        }
    }
    return done;
}

static BOOL io_task_takes_hold(const struct M68KEmuContext *ctx,
                               const struct Task *task)
{
    for (const struct M68KHoldWaiter *hw = ctx->hold_exiting; hw; hw = hw->next)
        if (hw->task == task)
            return TRUE;
    return FALSE;
}

static void io_task_end_tag(struct M68KIoMap *m, struct Task *task, BOOL hold)
{
    if (hold)
        m->departed = task;
    if (m->submitter == task)
        m->submitter = NULL;
}

/* DOS frees a Process with its port, and a device can still reply later.
   Let the reply go to the port behind the request. One that is already on
   the old port moves with its type. A handler reply can be unlinked with
   the same type, so look for it on the list. Nodes whose links match all
   the way from the head can form a cycle only through the header, and a
   NULL lh_Tail excludes that, so the walk ends. If a link does not match
   first, the list is damaged: leave the message and its port as they are.
   TRUE if the message named the old port. */
static BOOL io_leave_port(const struct IORequest *io, struct Message *msg, struct MsgPort *old)
{
    struct MsgPort *port = (struct MsgPort *)((UBYTE *)io + io->io_Message.mn_Length);

    if (!old || msg->mn_ReplyPort != old)
        return FALSE;
#if defined(__AROSEXEC_SMP__)
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    (void)KernelBase;
#endif
    Disable();
#if defined(__AROSEXEC_SMP__)
    KrnSpinLock(&old->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
    KrnSpinLock(&port->mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
#endif
    struct List *list = &old->mp_MsgList;
    struct Node *pred = (struct Node *)&list->lh_Head, *n = list->lh_Head;
    BOOL sound = !list->lh_Tail;
    while (sound && n != (struct Node *)&list->lh_Tail)
    {
        sound = n && n->ln_Pred == pred && n->ln_Succ && n->ln_Succ->ln_Pred == n;
        if (!sound || n == &msg->mn_Node)
            break;
        pred = n;
        n = n->ln_Succ;
    }
    if (sound)
    {
        if (n == &msg->mn_Node)
        {
            Remove(n);
            AddTail(&port->mp_MsgList, n);
        }
        msg->mn_ReplyPort = port;
    }
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&port->mp_SpinLock);
    KrnSpinUnLock(&old->mp_SpinLock);
#endif
    Enable();
    return TRUE;
}

static void io_task_end_proc_port(struct M68KEmuContext *ctx, struct M68KIoMap *m,
                                  struct Task *task, struct MsgPort *proc_port,
                                  BOOL keep_input, BOOL hold)
{
    struct IORequest *io = m->native;
    ULONG addr = m->m68k;
    const BOOL held = m->waiters || m->waiting;
    /* A second child could own the other port of an audio request. It could
       end while this one drains, and take over the only tag. */
    const struct MsgPort *start_port = m->kind == DEV_AUDIO ?
                                       ((struct IOAudio *)io)->ioa_WriteMsg.mn_ReplyPort : NULL;
    const BOOL own_ports = !start_port ||
                           (start_port == proc_port && io->io_Message.mn_ReplyPort == proc_port);
    /* A free node is off the port and out of the device, so its callers only
       have to return. With another type a DoIO() can still be inside the
       device. A running handler control keeps the old type and its waiting
       mark. The queue mark of a timer request is clear only when nothing is
       left to collect. */
    const BOOL collected = own_ports &&
        (m->kind == DEV_TIMER ? !m->queued :
         io->io_Message.mn_Node.ln_Type == NT_FREEMSG && !(m->waiting && input_handler_command(m)));

    if ((!held || collected) && !m->draining && !keep_input)
    {
        if (!m->queued && CheckIO(io))
        {
            if (io->io_Message.mn_ReplyPort == proc_port)
                io->io_Message.mn_ReplyPort = NULL;
            /* A late caller can still write the child's request. */
            if (held)
                io_task_end_tag(m, task, hold);
            if (m->kind != DEV_AUDIO)
                return;
            struct Message *start = &((struct IOAudio *)io)->ioa_WriteMsg;
            if (start->mn_ReplyPort == proc_port && start->mn_Node.ln_Type != NT_MESSAGE)
            {
                audio_discard_write_msg(start);
                start->mn_ReplyPort = NULL;
            }
            if (start->mn_ReplyPort != proc_port)
                return;
        }
        if (!held && m->queued && io_drain_bounded(ctx, m, task, proc_port, TRUE, NULL) &&
            (m->native != io || m->m68k != addr ||
             (io->io_Message.mn_ReplyPort != proc_port &&
              (m->kind != DEV_AUDIO ||
               ((struct IOAudio *)io)->ioa_WriteMsg.mn_ReplyPort != proc_port))))
        {
            if (m->native == io && m->m68k == addr && m->queued && m->submitter == task)
                io_task_end_tag(m, task, hold);
            return;
        }
    }
    if (m->native == io && m->m68k == addr)
    {
        /* The port goes with the Process. The native request stays, and
           m68k_devices_task_end() gives it another one. */
        m->lost_process_port = TRUE;
        m->close_deferred = TRUE;
        io_task_end_tag(m, task, hold);
    }
}

/* Drain queued submissions to the departing task and inspect either reply
   destination for its embedded Process port, regardless of submitter. */
void m68k_devices_task_end(struct M68KEmuContext *ctx, struct Task *task,
                           struct MsgPort *proc_port)
{
    BOOL hold;

    if (!task)
        return;
    hold = io_task_takes_hold(ctx, task);
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (!m->native || m->lost_process_port)
            continue;
        struct MsgPort *rp = m->native->io_Message.mn_ReplyPort;
        BOOL keep_input = input_reply_may_be_linked(m);
        if (proc_port &&
            (rp == proc_port ||
             (m->kind == DEV_AUDIO &&
              ((struct IOAudio *)m->native)->ioa_WriteMsg.mn_ReplyPort == proc_port)))
        {
            io_task_end_proc_port(ctx, m, task, proc_port, keep_input, hold);
            continue;
        }
        if (!m->queued)
            continue;
        if (m->waiters || m->waiting || m->draining || keep_input || m->ownport ||
            m->submitter != task || !rp ||
            ((rp->mp_Flags & PF_ACTION) == PA_IGNORE && !rp->mp_SigTask) ||
            port_targets_other(rp, task, proc_port))
        {
            if (m->submitter == task)
                io_task_end_tag(m, task, hold);
            continue;
        }
        struct IORequest *io = m->native;
        ULONG addr = m->m68k;
        if (!io_drain_bounded(ctx, m, task, proc_port, TRUE, NULL) &&
            m->native == io && m->m68k == addr)
            io_task_end_tag(m, task, hold);
    }
    /* The lock stays held from here. Besides the requests that are lost, a
       second Process's audio request can name this port, and a peer can have
       sent one again during a drain. */
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];
        struct IORequest *io = m->native;

        if (!io)
            continue;
        BOOL named = io_leave_port(io, &io->io_Message, proc_port);
        if (m->kind == DEV_AUDIO)
            named |= io_leave_port(io, &((struct IOAudio *)io)->ioa_WriteMsg, proc_port);
        if (named)
            m->lost_process_port = m->close_deferred = TRUE;
    }
    /* Only a child takes a hold, and m68k_devices_take_hold() clears its
       address then. Another task must not leave its address behind: a later
       child can have the same one. A peer can have taken a reply meanwhile. */
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS && !hold; i++)
        if (ctx->ioreqs[i].submitter == task)
            ctx->ioreqs[i].submitter = NULL;
}

/* Collect the slots this departing child left outstanding and clear its
   transient departed tag so a later task at the same address cannot alias. */
BOOL m68k_devices_take_hold(struct M68KEmuContext *ctx, struct Task *task,
                            ULONG slots[2])
{
    slots[0] = 0;
    slots[1] = 0;
    if (!task)
        return FALSE;
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (!m->native)
            continue;
        if (m->departed == task ||
            (m->submitter == task && (m->queued || m->waiters || m->waiting || m->draining)))
        {
            slots[i / 32] |= 1UL << (i & 31);
            if (m->departed == task)
                m->departed = NULL;
        }
        if (m->submitter == task)
            m->submitter = NULL;
    }
    return slots[0] != 0 || slots[1] != 0;
}

/* The device can retain a pointer into any part of the program arena. */
BOOL m68k_devices_busy(const struct M68KEmuContext *ctx)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        const struct M68KIoMap *m = &ctx->ioreqs[i];

        /* A handler control has already finished using the program's memory
           when it posts its reply. */
        if (m->native && (m->waiters || m->waiting || m->draining || m->lost_process_port ||
                          (m->queued && !input_handler_command(m))))
            return TRUE;
    }
    return FALSE;
}

/* Called from M68KEmu_DestroyContext() after input and audio cleanup and
   before m68k_port_twins_cleanup(). Drain and close any remaining open
   devices. A timed-out request retains its allocation and port; skip a
   request that may already name a departed Process port. */
void m68k_devices_cleanup(struct M68KEmuContext *ctx)
{
    /* Copies first. A copy that does not complete keeps its open, so the
       device it can still reply from stays open. */
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];

        if (!m->native || !m->copy_owner || m->lost_process_port || m->waiters || m->waiting ||
            m->draining || input_reply_may_be_linked(m))
            continue;
        if (!m->queued || io_drain_bounded(ctx, m, NULL, NULL, FALSE, NULL))
            io_release(ctx, m);
    }
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *m = &ctx->ioreqs[i];
        struct IORequest *io = m->native;

        if (!io || m->copy_owner || m->kind == DEV_AUDIO || m->lost_process_port ||
            m->waiters || m->waiting || m->draining || input_reply_may_be_linked(m) || io_has_copy(ctx, m))
            continue;
        if (m->queued && !io_drain_bounded(ctx, m, NULL, NULL, FALSE, NULL))
            continue;
        if (m->kind == DEV_INPUT)
        {
            ULONG addr = m->m68k;

            input_remove_handlers(ctx, m, NULL);
            if (m->native != io || m->m68k != addr || m->kind != DEV_INPUT ||
                m->lost_process_port || m->waiters || m->waiting || m->draining || m->queued ||
                input_reply_may_be_linked(m))
                continue;
        }
        if (m->ownport)
            io_port_task(m->ownport, FindTask(NULL));
        CloseDevice(io);
        if (m->console_window)
            m68k_console_unit_free(ctx, m);
        if (m->ownport)
            io_port_task(m->ownport, NULL);
        io_release(ctx, m);
    }
    if (ctx->held_children)
        m68k_child_holds_cleanup(ctx, !ctx->eng_kept && !m68k_devices_busy(ctx));
}

/* Collect a non-audio request for CloseDevice(): TRUE when it can be freed. */
static BOOL io_close_ready(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    ULONG addr = m->m68k;
    struct IORequest *io = m->native;
    const struct M68KIoMap *owner = m->copy_owner;
    const void *window = owner ? owner->console_window : m->console_window;
    BOOL has_unit = m->kind == DEV_TIMER || io->io_Unit != NULL;
    BOOL aborted = FALSE;
    ULONG ticks = 0;

    for (;;)
    {
        if (m->lost_process_port)
            return FALSE;
        BOOL busy = m->waiters || m->waiting || m->draining;
        if (!busy && m->kind == DEV_INPUT && !m->copy_owner)
        {
            input_remove_handlers(ctx, m, NULL);
            if (m->native != io || m->m68k != addr || m->kind != DEV_INPUT ||
                m->lost_process_port)
                return FALSE;
            busy = m->waiters || m->waiting || m->draining;
        }
        if (!busy)
        {
            if (!m->queued || CheckIO(io))
                break;
            if (input_reply_may_be_linked(m))
            {
                m->close_deferred = TRUE;
                return FALSE;
            }
            m->close_deferred = TRUE;
            aborted = TRUE;
            if (io_drain_bounded(ctx, m, NULL, NULL, TRUE, &ticks))
            {
                if (m->native != io || m->m68k != addr || m->lost_process_port)
                    return FALSE;
                if (!m->waiters && !m->waiting && !m->draining && !m->queued &&
                    !input_reply_may_be_linked(m))
                    break;
            }
            if (m->native != io || m->m68k != addr || m->lost_process_port ||
                input_reply_may_be_linked(m))
                return FALSE;
            if (!m->waiters && !m->waiting && !m->draining)
                return FALSE;
            /* A peer may also have moved the copy during the drain. */
            if (m->copy_owner != owner)
                return FALSE;
            continue;
        }
        if (ticks >= IO_DRAIN_TICKS)
        {
            m->close_deferred = TRUE;
            return FALSE;
        }
        BOOL do_abort = !aborted && has_unit && !input_reply_may_be_linked(m) && !CheckIO(io);
        aborted |= do_abort;
        /* A collected request looks idle while a late waiter is inside. */
        if (do_abort || (!m->waiting && !m->draining))
            m->close_deferred = TRUE;
        ticks++;
        /* Abort under the lock: a peer that finishes its wait can close and
           free this request as soon as the lock is released. */
        if (do_abort)
            AbortIO(io);
        m68k_gil_release(ctx);
        Delay(1);
        m68k_gil_obtain(ctx);
        /* A peer can reuse both request addresses on another window.
           Check before collecting a reply or aborting any more work. */
        if (m->native != io || m->m68k != addr || m->copy_owner != owner ||
            (owner ? owner->console_window : m->console_window) != window)
            return FALSE;
    }
    if (m->queued && io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
    {
        if (!io_unlink_reply(m))
            return FALSE;
        /* Closing the open does not name a copy's old stack frame. */
        if (!m->copy_owner || m->pending || m->result_pending)
        {
            m68k_ioreq_out(ctx, io);
            if (m68k_in_mem(ctx, addr, IO_MSGTYPE + 1))
                ctx->mem[addr + IO_MSGTYPE] = NT_FREEMSG;
        }
    }
    return TRUE;
}

/* Copies contain no open identity beyond the device and unit. Only the
   last matching open can take their replies and close their device. */
static struct M68KIoMap *io_equal_open(struct M68KEmuContext *ctx, struct M68KIoMap *open)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        struct M68KIoMap *other = &ctx->ioreqs[i];

        if (other != open && other->native && other->kind == open->kind &&
            !other->copy_owner && !other->close_deferred &&
            other->native->io_Device == open->native->io_Device &&
            other->native->io_Unit == open->native->io_Unit)
            return other;
    }
    return NULL;
}

/* Collect the copies and the open together, also for CloseWindow. */
static BOOL io_close_open(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    const ULONG addr = m->m68k;
    struct IORequest *io = m->native;
    const void *window = m->console_window;
    BOOL ready;

    do
    {
        /* Each copy is collected like the open. Meanwhile the open takes
           no new copy and no new work. */
        ready = TRUE;
        for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        {
            struct M68KIoMap *copy = &ctx->ioreqs[i];

            if (!copy->native || copy->copy_owner != m)
                continue;
            m->close_deferred = TRUE;
            struct M68KIoMap *other = io_equal_open(ctx, m);
            if (other)
            {
                copy->copy_owner = other;
                /* The move cannot restore a lost Process port. */
                copy->close_deferred = copy->lost_process_port;
                continue;
            }
            const BOOL collected = io_close_ready(ctx, copy);
            if (m->native != io || m->m68k != addr || m->console_window != window)
                return FALSE;
            if (collected)
                io_release(ctx, copy);
            else if (copy->copy_owner == m)
                ready = FALSE;
        }
        if (!ready || !io_close_ready(ctx, m) || m->console_window != window)
            return FALSE;
        /* The open's own collection can release the program lock. */
    } while (io_has_copy(ctx, m));
    CloseDevice(io);
    if (m->console_window)
        m68k_console_unit_free(ctx, m);
    io_release(ctx, m);
    return TRUE;
}

/* A drain can drop the lock. Look again from the beginning in case a
   peer opened another unit in a lower slot. Bound churn as well. */
BOOL m68k_console_close_window(struct M68KEmuContext *ctx, const void *window)
{
    ULONG attempts = 0;
    for (;;)
    {
        ULONG i;
        for (i = 0; i < M68KEMU_MAX_IOREQS; i++)
        {
            const struct M68KIoMap *m = &ctx->ioreqs[i];
            if (m->native && m->kind == DEV_CONSOLE && !m->copy_owner &&
                m->console_window == window)
                break;
        }
        if (i == M68KEMU_MAX_IOREQS)
            return TRUE;
        struct M68KIoMap *m = &ctx->ioreqs[i];
        const struct IORequest *io = m->native;
        const ULONG addr = m->m68k;
        /* A peer can collect the abort and close the open during a
           drain. Only the original binding can still be busy. */
        if (attempts++ == M68KEMU_MAX_IOREQS ||
            (!io_close_open(ctx, m) && m->native == io && m->m68k == addr &&
             m->console_window == window))
        {
            m68k_log(ctx, "CloseWindow deferred while console.device is busy");
            return FALSE;
        }
    }
}

/* exec -450: CloseDevice(A1=ioRequest) */
IPTR m68k_CloseDevice(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KIoMap *m = io_find(ctx, M68KEmu_GetA(cpu, 1));

    /* A copy does not own the open. CloseWindow may already have closed it. */
    if (!m || m->copy_owner)
        return 0;
    if (m->kind == DEV_AUDIO)
        audio_close(ctx, m, FALSE);
    else
        io_close_open(ctx, m);
    return 0;
}

/* The m68k InputEvent union is four bytes, even when it holds an address.
   The payload area after each shadow holds the largest known 68k payload
   (IENewTablet, 32 bytes). Input task work and storage are bounded. */
enum {
    IE_NEXT = 0, IE_CLASS = 4, IE_SUBCLASS = 5, IE_CODE = 6, IE_QUALIFIER = 8,
    IE_POSITION = 10, IE_SECONDS = 14, IE_MICROS = 18, IE_SIZE = 22,
    IE_STRIDE = IE_SIZE + 32, INPUT_CHAIN_LIMIT = 64
};

union InputPayload
{
    struct IEPointerPixel pixel;
    struct IEPointerTablet tablet;
    struct IENewTablet newtablet;
};

struct M68KInputHandler
{
    struct Interrupt interrupt;
    struct M68KInputHandler *next;
    struct M68KEmuContext *ctx;
    struct M68KIoMap *open;
    BOOL from_copy;
    struct Task *task;
    ULONG guest, events;
    struct timerequest timer;   /* used only by the input.device task */
    struct InputEvent *original[INPUT_CHAIN_LIMIT];
    struct {
        ULONG guest;
        struct InputEvent *origin;
        BOOL inplace;
        struct InputEvent event;
        union InputPayload payload;
    } output[INPUT_CHAIN_LIMIT];
};

/* Interrupt offsets in the 68k ABI. The program can replace is_Data
   and is_Code at any time while the Interrupt is installed. */
enum { INPUT_PRI = 9, INPUT_DATA = 14, INPUT_CODE = 18, INPUT_INTERRUPT_SIZE = 22 };

static ULONG input_guest_code(struct M68KEmuContext *ctx, ULONG guest)
{
    ULONG code;

    if ((guest & 1) || !m68k_in_mem(ctx, guest, INPUT_INTERRUPT_SIZE))
        return 0;
    code = m68k_read32(ctx, guest + INPUT_CODE);
    return !(code & 1) && m68k_in_mem(ctx, code, 4) ? code : 0;
}

static BOOL input_has_xy(const struct InputEvent *event)
{
    return event->ie_Class == IECLASS_RAWMOUSE || event->ie_Class == IECLASS_POINTERPOS ||
           event->ie_Class == IECLASS_NEWMOUSE ||
           (event->ie_Class == IECLASS_NEWPOINTERPOS && event->ie_SubClass == IESUBCLASS_COMPATIBLE);
}

static void input_event_to_guest(struct M68KEmuContext *ctx, ULONG addr, const struct InputEvent *event)
{
    ULONG pos = addr + IE_POSITION;

    ctx->mem[addr + IE_CLASS] = event->ie_Class;
    ctx->mem[addr + IE_SUBCLASS] = event->ie_SubClass;
    m68k_write16(ctx, addr + IE_CODE, event->ie_Code);
    m68k_write16(ctx, addr + IE_QUALIFIER, event->ie_Qualifier);
    m68k_write32(ctx, addr + IE_SECONDS, event->ie_TimeStamp.tv_secs);
    m68k_write32(ctx, addr + IE_MICROS, event->ie_TimeStamp.tv_micro);
    m68k_write32(ctx, pos, 0);

    if (event->ie_Class == IECLASS_RAWKEY)
    {
        ctx->mem[pos] = event->ie_Prev1DownCode;
        ctx->mem[pos + 1] = event->ie_Prev1DownQual;
        ctx->mem[pos + 2] = event->ie_Prev2DownCode;
        ctx->mem[pos + 3] = event->ie_Prev2DownQual;
    }
    else if (input_has_xy(event))
    {
        m68k_write16(ctx, pos, event->ie_X);
        m68k_write16(ctx, pos + 2, event->ie_Y);
    }
    else if (event->ie_Class == IECLASS_NEWPOINTERPOS && event->ie_EventAddress)
    {
        ULONG payload = addr + IE_SIZE;

        /* Pointer fields within a payload stay on the native side. */
        switch (event->ie_SubClass)
        {
        case IESUBCLASS_PIXEL:
        {
            const struct IEPointerPixel *p = event->ie_EventAddress;
            m68k_write32(ctx, payload, 0);
            m68k_write16(ctx, payload + 4, p->iepp_Position.X);
            m68k_write16(ctx, payload + 6, p->iepp_Position.Y);
            break;
        }
        case IESUBCLASS_TABLET:
        {
            const struct IEPointerTablet *p = event->ie_EventAddress;
            m68k_write16(ctx, payload, p->iept_Range.X);
            m68k_write16(ctx, payload + 2, p->iept_Range.Y);
            m68k_write16(ctx, payload + 4, p->iept_Value.X);
            m68k_write16(ctx, payload + 6, p->iept_Value.Y);
            m68k_write16(ctx, payload + 8, p->iept_Pressure);
            break;
        }
        case IESUBCLASS_NEWTABLET:
        {
            const struct IENewTablet *p = event->ie_EventAddress;
            m68k_write32(ctx, payload, 0);
            m68k_write16(ctx, payload + 4, p->ient_ScaledX);
            m68k_write16(ctx, payload + 6, p->ient_ScaledY);
            m68k_write16(ctx, payload + 8, p->ient_ScaledXFraction);
            m68k_write16(ctx, payload + 10, p->ient_ScaledYFraction);
            m68k_write32(ctx, payload + 12, p->ient_TabletX);
            m68k_write32(ctx, payload + 16, p->ient_TabletY);
            m68k_write32(ctx, payload + 20, p->ient_RangeX);
            m68k_write32(ctx, payload + 24, p->ient_RangeY);
            m68k_write32(ctx, payload + 28, 0);
            break;
        }
        default:
            return;
        }
        m68k_write32(ctx, pos, payload);
    }
}

static BOOL input_payload_from_guest(struct M68KInputHandler *handler, ULONG addr,
                                     struct InputEvent *event, union InputPayload *payload, ULONG count)
{
    struct M68KEmuContext *ctx = handler->ctx;
    APTR source = NULL;

    /* A pointer into our payload area can borrow the native-only fields
       of the corresponding event. An arbitrary guest address cannot. */
    if (addr >= handler->events + IE_SIZE)
    {
        ULONG offset = addr - handler->events - IE_SIZE;
        ULONG index = offset / IE_STRIDE;
        if (index < count && offset % IE_STRIDE == 0 &&
            handler->original[index]->ie_Class == event->ie_Class &&
            handler->original[index]->ie_SubClass == event->ie_SubClass)
            source = handler->original[index]->ie_EventAddress;
    }
    if (addr & 1)
        return FALSE;
    switch (event->ie_SubClass)
    {
    case IESUBCLASS_PIXEL:
        if (!source || !m68k_in_mem(ctx, addr, 8))
            return FALSE;
        payload->pixel.iepp_Screen = ((struct IEPointerPixel *)source)->iepp_Screen;
        if (!payload->pixel.iepp_Screen)
            return FALSE;
        payload->pixel.iepp_Position.X = (WORD)m68k_read16(ctx, addr + 4);
        payload->pixel.iepp_Position.Y = (WORD)m68k_read16(ctx, addr + 6);
        event->ie_EventAddress = &payload->pixel;
        return TRUE;
    case IESUBCLASS_TABLET:
        if (!m68k_in_mem(ctx, addr, 10))
            return FALSE;
        payload->tablet.iept_Range.X = m68k_read16(ctx, addr);
        payload->tablet.iept_Range.Y = m68k_read16(ctx, addr + 2);
        payload->tablet.iept_Value.X = m68k_read16(ctx, addr + 4);
        payload->tablet.iept_Value.Y = m68k_read16(ctx, addr + 6);
        payload->tablet.iept_Pressure = (WORD)m68k_read16(ctx, addr + 8);
        event->ie_EventAddress = &payload->tablet;
        return TRUE;
    case IESUBCLASS_NEWTABLET:
        if (!m68k_in_mem(ctx, addr, 32))
            return FALSE;
        memset(&payload->newtablet, 0, sizeof(payload->newtablet));
        if (source)
        {
            payload->newtablet.ient_CallBack = ((struct IENewTablet *)source)->ient_CallBack;
            payload->newtablet.ient_TagList = ((struct IENewTablet *)source)->ient_TagList;
        }
        payload->newtablet.ient_ScaledX = m68k_read16(ctx, addr + 4);
        payload->newtablet.ient_ScaledY = m68k_read16(ctx, addr + 6);
        payload->newtablet.ient_ScaledXFraction = m68k_read16(ctx, addr + 8);
        payload->newtablet.ient_ScaledYFraction = m68k_read16(ctx, addr + 10);
        payload->newtablet.ient_TabletX = m68k_read32(ctx, addr + 12);
        payload->newtablet.ient_TabletY = m68k_read32(ctx, addr + 16);
        payload->newtablet.ient_RangeX = m68k_read32(ctx, addr + 20);
        payload->newtablet.ient_RangeY = m68k_read32(ctx, addr + 24);
        if (!payload->newtablet.ient_RangeX || !payload->newtablet.ient_RangeY)
            return FALSE;
        event->ie_EventAddress = &payload->newtablet;
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOL input_event_from_guest(struct M68KInputHandler *handler, ULONG addr,
                                   ULONG slot, ULONG count)
{
    struct M68KEmuContext *ctx = handler->ctx;
    struct InputEvent *event = &handler->output[slot].event;
    ULONG pos = addr + IE_POSITION;

    memset(event, 0, sizeof(*event));
    event->ie_Class = ctx->mem[addr + IE_CLASS];
    event->ie_SubClass = ctx->mem[addr + IE_SUBCLASS];
    event->ie_Code = m68k_read16(ctx, addr + IE_CODE);
    event->ie_Qualifier = m68k_read16(ctx, addr + IE_QUALIFIER);
    event->ie_TimeStamp.tv_secs = m68k_read32(ctx, addr + IE_SECONDS);
    event->ie_TimeStamp.tv_micro = m68k_read32(ctx, addr + IE_MICROS);

    if (event->ie_Class == IECLASS_RAWKEY)
    {
        event->ie_Prev1DownCode = ctx->mem[pos];
        event->ie_Prev1DownQual = ctx->mem[pos + 1];
        event->ie_Prev2DownCode = ctx->mem[pos + 2];
        event->ie_Prev2DownQual = ctx->mem[pos + 3];
    }
    else if (input_has_xy(event))
    {
        event->ie_X = (WORD)m68k_read16(ctx, pos);
        event->ie_Y = (WORD)m68k_read16(ctx, pos + 2);
    }
    else
    {
        ULONG pointer = m68k_read32(ctx, pos);
        if (pointer)
            return event->ie_Class == IECLASS_NEWPOINTERPOS &&
                   input_payload_from_guest(handler, pointer, event, &handler->output[slot].payload, count);
        if (event->ie_Class == IECLASS_NEWPOINTERPOS)
        {
            if (event->ie_SubClass == IESUBCLASS_PIXEL)
                return FALSE; /* Intuition dereferences the pixel payload and screen. */
            if (event->ie_SubClass == IESUBCLASS_TABLET || event->ie_SubClass == IESUBCLASS_NEWTABLET)
                return TRUE;
        }

        /* Keep opaque native addresses attached to the original event.
           Never reinterpret guest data as a native object pointer. */
        struct InputEvent *original = handler->output[slot].origin;
        if (original && original->ie_Class == event->ie_Class && original->ie_SubClass == event->ie_SubClass)
            event->ie_EventAddress = original->ie_EventAddress;
        else if (event->ie_Class != IECLASS_NULL && event->ie_Class != IECLASS_TIMER &&
                 event->ie_Class != IECLASS_DISKINSERTED && event->ie_Class != IECLASS_DISKREMOVED &&
                 event->ie_Class != IECLASS_NEWPREFS)
            return FALSE;
    }
    return TRUE;
}

/* The payload of a pointer position event belongs to whoever made the
   event: commodities.library, for one, frees the payload of each event it
   passes down when it is called again. A native event therefore never gets
   a payload address of ours. */
static APTR input_owned_payload(const struct InputEvent *event)
{
    return event->ie_Class == IECLASS_NEWPOINTERPOS &&
           (event->ie_SubClass == IESUBCLASS_PIXEL || event->ie_SubClass == IESUBCLASS_TABLET ||
            event->ie_SubClass == IESUBCLASS_NEWTABLET) ? event->ie_EventAddress : NULL;
}

/* Decide how a staged event reaches the native chain. The native event is
   rewritten when that leaves its payload address alone: neither side has a
   payload, or both have one of the same kind, and then the values go into
   the native payload. In every other case the staged copy takes its place
   in the chain and the native event stays as it was. */
static void input_event_place(struct M68KInputHandler *handler, ULONG slot)
{
    struct InputEvent *origin = handler->output[slot].origin;
    APTR theirs, ours;

    handler->output[slot].inplace = FALSE;
    if (!origin)
        return;
    theirs = input_owned_payload(origin);
    ours = input_owned_payload(&handler->output[slot].event);
    if (theirs && ours && origin->ie_SubClass == handler->output[slot].event.ie_SubClass)
        handler->output[slot].inplace = TRUE;
    else if (theirs || ours)
        handler->output[slot].origin = NULL;
}

static void input_payload_commit(struct InputEvent *origin, struct InputEvent *event,
                                 const union InputPayload *payload)
{
    switch (origin->ie_SubClass)
    {
    case IESUBCLASS_PIXEL:
        ((struct IEPointerPixel *)origin->ie_EventAddress)->iepp_Position = payload->pixel.iepp_Position;
        break;
    case IESUBCLASS_TABLET:
        *(struct IEPointerTablet *)origin->ie_EventAddress = payload->tablet;
        break;
    case IESUBCLASS_NEWTABLET:
    {
        struct IENewTablet *tablet = origin->ie_EventAddress;

        tablet->ient_ScaledX = payload->newtablet.ient_ScaledX;
        tablet->ient_ScaledY = payload->newtablet.ient_ScaledY;
        tablet->ient_ScaledXFraction = payload->newtablet.ient_ScaledXFraction;
        tablet->ient_ScaledYFraction = payload->newtablet.ient_ScaledYFraction;
        tablet->ient_TabletX = payload->newtablet.ient_TabletX;
        tablet->ient_TabletY = payload->newtablet.ient_TabletY;
        tablet->ient_RangeX = payload->newtablet.ient_RangeX;
        tablet->ient_RangeY = payload->newtablet.ient_RangeY;
        break;
    }
    }
    event->ie_EventAddress = origin->ie_EventAddress;
}

static struct InputEvent *input_dispatch(struct M68KInputHandler *handler, struct InputEvent *head)
{
    struct M68KEmuContext *ctx = handler->ctx;
    ULONG regs[15] = {0};
    ULONG in = 0, out = 0, addr, code;
    struct InputEvent *event;

    if (ctx->faulted || !handler->task)
        return head;
    struct M68KTaskState *owner = m68k_ts_find(ctx, handler->task);
    if (!owner || !((handler->task == ctx->emu_task) ? ctx->running : owner->running))
        return head;
    if (!(code = input_guest_code(ctx, handler->guest)))
        return head;

    for (event = head; event && in < INPUT_CHAIN_LIMIT; event = event->ie_NextEvent, in++)
    {
        addr = handler->events + in * IE_STRIDE;
        handler->original[in] = event;
        input_event_to_guest(ctx, addr, event);
        m68k_write32(ctx, addr + IE_NEXT, event->ie_NextEvent ? addr + IE_STRIDE : 0);
    }
    if (event)
        return head;
    regs[8] = head ? handler->events : 0;
    regs[9] = m68k_read32(ctx, handler->guest + INPUT_DATA);
    regs[14] = ctx->m68k_sysbase;
    m68k_input_refresh_mouse(ctx);
    if (!M68KEmu_CallInputCallback(ctx, code, regs, &addr) || ctx->faulted)
        return head;

    /* Validate and stage the entire result before changing any native node. */
    while (addr)
    {
        ULONG offset = addr - handler->events;
        ULONG index = offset / IE_STRIDE;
        if (out == INPUT_CHAIN_LIMIT || (addr & 1) || !m68k_in_mem(ctx, addr, IE_SIZE))
            return head;
        for (ULONG i = 0; i < out; i++)
            if (handler->output[i].guest == addr)
                return head;
        handler->output[out].guest = addr;
        handler->output[out].origin = index < in && offset % IE_STRIDE == 0 ? handler->original[index] : NULL;
        if (!input_event_from_guest(handler, addr, out, in))
            return head;
        input_event_place(handler, out);
        out++;
        addr = m68k_read32(ctx, addr + IE_NEXT);
    }
    event = NULL;
    while (out)
    {
        --out;
        struct InputEvent *next = handler->output[out].origin;
        if (!next)
            next = &handler->output[out].event;
        else
        {
            if (handler->output[out].inplace)
                input_payload_commit(next, &handler->output[out].event, &handler->output[out].payload);
            *next = handler->output[out].event;
        }
        next->ie_NextEvent = event;
        event = next;
    }
    return event;
}

/* The caller zeroes its stack port, including the unlocked SMP spinlock. */
static void input_reply_port(struct MsgPort *port)
{
    port->mp_Node.ln_Type = NT_MSGPORT;
    port->mp_Flags = PA_SIGNAL;
    port->mp_SigBit = SIGB_SINGLE;
    port->mp_SigTask = FindTask(NULL);
    NEWLIST(&port->mp_MsgList);
}

static struct InputEvent *input_wait_dispatch(struct M68KInputHandler *handler, struct InputEvent *head)
{
    struct M68KEmuContext *ctx = handler->ctx;
    struct IORequest *timer = &handler->timer.tr_node;
    struct MsgPort port = {0};

    /* The timer reply wakes the bid on the lock's private bit. */
    input_reply_port(&port);
    port.mp_SigBit = SIGB_M68KEMU;
    timer->io_Message.mn_ReplyPort = &port;
    timer->io_Command = TR_ADDREQUEST;
    handler->timer.tr_time.tv_secs = 0;
    handler->timer.tr_time.tv_micro = 20000;

    /* A grant or an owner waiting for input can end the bid early. */
    SendIO(timer);
    BOOL held = m68k_gil_hold_until(ctx, timer);
    if (!CheckIO(timer))
        AbortIO(timer);
    WaitIO(timer);
    if (held)
    {
        head = input_dispatch(handler, head);
        m68k_gil_unhold(ctx);
    }
    SetSignal(0, SIGF_M68KEMU);
    timer->io_Message.mn_ReplyPort = NULL;
    return head;
}

/* DoSyncAction waits on SIGF_INTUITION. The input task can also preempt
   the caller before Wait, or wake it before the device replies. In both
   cases look for the original event on the caller's native stack. If an
   earlier handler replaced it, the bid itself rechecks the owner's wait. */
static BOOL input_can_bid(const struct M68KInputOwner *owner, const struct InputEvent *event)
{
    if (owner->waiting)
        return FALSE;
    for (ULONG i = 0; event && i < INPUT_CHAIN_LIMIT; i++, event = event->ie_NextEvent)
        if ((IPTR)event >= owner->lower && (IPTR)event < owner->upper)
            return FALSE;
    return event == NULL;  /* input_dispatch cannot deliver a longer chain */
}

static AROS_UFH2(struct InputEvent *, input_handler_entry,
    AROS_UFHA(struct InputEvent *, head, A0),
    AROS_UFHA(APTR, data, A1))
{
    AROS_USERFUNC_INIT
    struct M68KInputHandler *handler = data;
    struct M68KEmuContext *ctx = handler->ctx;
    struct M68KInputOwner owner;

    /* Never publish the input task as the program's ThisTask. */
    if (m68k_gil_try_hold(ctx, &owner))
    {
        head = input_dispatch(handler, head);
        m68k_gil_unhold(ctx);
    }
    else if (input_can_bid(&owner, head))
        head = input_wait_dispatch(handler, head);
    return head;
    AROS_USERFUNC_EXIT
}

void m68k_input_init(struct M68KEmuContext *ctx)
{
    InitSemaphore(&ctx->input_control);
}

/* Keep handler records and their open requests stable across native DoIO.
   Never wait for the control semaphore while holding the program lock. */
static void input_control_obtain(struct M68KEmuContext *ctx)
{
    if (!AttemptSemaphore(&ctx->input_control))
    {
        m68k_gil_release(ctx);
        ObtainSemaphore(&ctx->input_control);
        m68k_gil_obtain(ctx);
    }
}

static BYTE input_handler_io(struct M68KInputHandler *handler, UWORD command)
{
    struct M68KEmuContext *ctx = handler->ctx;
    struct IOStdReq req = {0};
    struct MsgPort port = {0};
    BOOL held;
    BYTE error;

    /* A private reply port also works during teardown from a different
       task, after the guest's original reply port may have gone away. */
    input_reply_port(&port);
    req.io_Message.mn_ReplyPort = &port;
    req.io_Message.mn_Length = sizeof(req);
    req.io_Device = handler->open->native->io_Device;
    req.io_Unit = handler->open->native->io_Unit;
    req.io_Command = command;
    req.io_Data = &handler->interrupt;

    /* input.device processes this request on the same task as callbacks.
       Let callbacks take the program lock while the command is in flight.
       Final context destruction may arrive without any guest task left. */
    held = __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) == port.mp_SigTask;
    if (held)
        m68k_gil_release(ctx);
    error = (BYTE)DoIO((struct IORequest *)&req);
    if (held)
        m68k_gil_obtain(ctx);
    return error;
}

static void input_unlink_handler(struct M68KInputHandler **link)
{
    struct M68KInputHandler *handler = *link;

    *link = handler->next;
    CloseDevice(&handler->timer.tr_node);
    M68KEmu_HeapFree(handler->ctx, handler->events, INPUT_CHAIN_LIMIT * IE_STRIDE);
    FreeVec(handler);
}

static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task)
{
    struct M68KInputHandler **link = &ctx->input_handlers;
    BOOL lock = m || task;

    if (lock)
    {
        struct IORequest *io = m ? m->native : NULL;
        ULONG addr = m ? m->m68k : 0;

        input_control_obtain(ctx);
        if (m && (m->native != io || m->m68k != addr || m->kind != DEV_INPUT))
        {
            ReleaseSemaphore(&ctx->input_control);
            return;
        }
    }

    while (*link)
    {
        struct M68KInputHandler *handler = *link;
        if ((!m || handler->open == m) && (!task || handler->task == task))
        {
            /* The registering copy can already be gone. Resolve its
               surviving open under input_control, after any lock drop. */
            if (m && handler->from_copy)
            {
                struct M68KIoMap *other = io_equal_open(ctx, m);
                if (other)
                {
                    handler->open = other;
                    link = &handler->next;
                    continue;
                }
            }
            /* AROS input.device accepts removal of an installed node for
               the lifetime of the open and replies after unlinking it. */
            input_handler_io(handler, IND_REMHANDLER);
            input_unlink_handler(link);
        }
        else
            link = &handler->next;
    }
    /* A CloseDevice caller still owns the GIL and can close its open
       before another control command can access the request. */
    if (lock)
        ReleaseSemaphore(&ctx->input_control);
}

void m68k_input_task_end(struct M68KEmuContext *ctx)
{
    input_remove_handlers(ctx, NULL, FindTask(NULL));
}

void m68k_input_cleanup(struct M68KEmuContext *ctx)
{
    m68k_gt_disp_cleanup(ctx);
    input_remove_handlers(ctx, NULL, NULL);
    M68KEmu_FreeInputCallback(ctx);
}

static BYTE input_handler_request(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    ULONG guest = m68k_read32(ctx, m->m68k + IO_DATA);
    struct M68KInputHandler **link = &ctx->input_handlers;
    struct M68KInputHandler *handler;
    BYTE error;

    while (*link && (*link)->guest != guest)
        link = &(*link)->next;
    if (m->native->io_Command == IND_REMHANDLER)
    {
        if (!*link)
            return IOERR_BADADDRESS;
        error = input_handler_io(*link, IND_REMHANDLER);
        if (!error)
            input_unlink_handler(link);
        return error;
    }
    if (*link)
        return IOERR_UNITBUSY;
    if (!input_guest_code(ctx, guest))
        return IOERR_BADADDRESS;
    handler = AllocVec(sizeof(*handler), MEMF_PUBLIC | MEMF_CLEAR);
    if (!handler)
        return IOERR_OPENFAIL;
    handler->ctx = ctx;
    handler->events = M68KEmu_HeapAlloc(ctx, INPUT_CHAIN_LIMIT * IE_STRIDE, 0);
    if (!handler->events || !M68KEmu_PrepareInputCallback(ctx))
    {
        if (handler->events)
            M68KEmu_HeapFree(ctx, handler->events, INPUT_CHAIN_LIMIT * IE_STRIDE);
        FreeVec(handler);
        return IOERR_OPENFAIL;
    }
    /* The handler belongs to the open: a copy can be freed while it is in. */
    handler->from_copy = m->copy_owner != NULL;
    handler->open = m->copy_owner ? m->copy_owner : m;
    handler->task = FindTask(NULL);
    handler->guest = guest;
    handler->timer.tr_node.io_Message.mn_Length = sizeof(handler->timer);
    if (OpenDevice(TIMERNAME, UNIT_MICROHZ, &handler->timer.tr_node, 0))
    {
        M68KEmu_HeapFree(ctx, handler->events, INPUT_CHAIN_LIMIT * IE_STRIDE);
        FreeVec(handler);
        return IOERR_OPENFAIL;
    }
    handler->interrupt.is_Node.ln_Type = NT_INTERRUPT;
    handler->interrupt.is_Node.ln_Name = (STRPTR)"m68kemu input handler";
    handler->interrupt.is_Node.ln_Pri = (BYTE)ctx->mem[guest + INPUT_PRI];
    handler->interrupt.is_Data = handler;
    handler->interrupt.is_Code = (VOID_FUNC)input_handler_entry;
    error = input_handler_io(handler, IND_ADDHANDLER);
    handler->next = ctx->input_handlers;
    ctx->input_handlers = handler;
    if (error)
        input_unlink_handler(&ctx->input_handlers);
    return error;
}

static void input_handler_complete(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    struct IORequest *io = m->native;
    ULONG addr = m->m68k;

    input_control_obtain(ctx);
    if (m->native == io && m->m68k == addr && m->kind == DEV_INPUT)
    {
        io->io_Error = input_handler_request(ctx, m);
        io->io_Flags = flags;
        io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        if (!(flags & IOF_QUICK))
        {
            m->queued = TRUE;
            m->submitter = FindTask(NULL);
            ReplyMsg(&io->io_Message);
        }
        m68k_ioreq_out(ctx, io);
    }
    ReleaseSemaphore(&ctx->input_control);
}

/* Events written with IND_WRITEEVENT are translated before submission. */
static struct InputEvent input_event;

/* Handler commands and refused events complete here with the given flags. */
static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    struct IOStdReq *sr = (struct IOStdReq *)m->native;
    ULONG a = m->m68k, e;
    struct InputEvent *ie = &input_event;

    if (input_handler_command(m))
    {
        struct IORequest *io = m->native;

        /* A peer must not reuse the request while the control drops the lock. */
        m->waiting = TRUE;
        input_handler_complete(ctx, m, flags);
        if (m->native == io && m->m68k == a)
            m->waiting = FALSE;
        return TRUE;
    }
    if (m->kind != DEV_INPUT || m->native->io_Command != IND_WRITEEVENT)
        return FALSE;
    e = m68k_read32(ctx, a + IO_DATA);
    if (!m68k_in_mem(ctx, e, 22))
    {
        io_refuse(ctx, m, flags, IOERR_BADLENGTH);
        return TRUE;
    }
    /* input.device queues only this event and ignores ie_NextEvent. */
    memset(ie, 0, sizeof(*ie));
    ie->ie_Class = ctx->mem[e + 4];
    ie->ie_SubClass = ctx->mem[e + 5];
    ie->ie_Code = m68k_read16(ctx, e + 6);
    ie->ie_Qualifier = m68k_read16(ctx, e + 8);
    if (ie->ie_Class == IECLASS_RAWKEY)
        memcpy(&ie->ie_position, ctx->mem + e + 10, 4);
    else if (ie->ie_Class == IECLASS_NULL || ie->ie_Class == IECLASS_TIMER || input_has_xy(ie))
    {
        ie->ie_X = (WORD)m68k_read16(ctx, e + 10);
        ie->ie_Y = (WORD)m68k_read16(ctx, e + 12);
    }
    else if (ie->ie_Class == IECLASS_NEWPOINTERPOS || m68k_read32(ctx, e + 10))
    {
        /* Other classes can hold a program address here. The pointer
           subclasses always do: Intuition follows it without a check. */
        io_refuse(ctx, m, flags, IOERR_NOCMD);
        return TRUE;
    }
    sr->io_Data = ie;
    sr->io_Length = sizeof(struct InputEvent);
    return FALSE;
}

/* Another task may have armed the port for its own DoIO() since. */
static void io_own_port_done(struct M68KIoMap *m)
{
    if (m->ownport && m->ownport->mp_SigTask == FindTask(NULL))
        io_port_task(m->ownport, NULL);
}

static BYTE io_do_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, BOOL *mine)
{
    struct IORequest *io = m->native;
    const ULONG addr = m->m68k;

    /* Match Exec before a peer close can see the waiting mark. An old
       NT_MESSAGE without IOF_QUICK would look like abortable work. */
    io->io_Flags = IOF_QUICK;
    io->io_Message.mn_Node.ln_Type = 0;
    if (m->kind != DEV_TIMER)
    {
        /* console.device types a read NT_MESSAGE before it links it, and
           an abort in between unlinks it. Let the program lock keep a
           peer's close out until the read is queued. */
        const BOOL begun = io->io_Device && m->kind == DEV_CONSOLE && io->io_Command == CMD_READ;
        if (begun)
            BeginIO(io);
        m68k_gil_release(ctx);
        if (io->io_Device)
        {
            if (!begun)
                BeginIO(io);
            io_wait_done(m, addr, io);
        }
        m68k_gil_obtain(ctx);
        if (m->m68k != addr || m->native != io)
        {
            *mine = FALSE;
            return IOERR_NOCMD;
        }
        io_own_port_done(m);
        if (!io->io_Device)
            return -1;
        /* A device can leave the node of a quick command free. That is not
           a peer's mark if this task has sent the last command. */
        if ((io->io_Flags & IOF_QUICK) && m->submitter == FindTask(NULL))
            return io->io_Error;
        return io_collect(m, addr, io, mine);
    }

    /* Match Exec DoIO's submission. Once BeginIO has run, even a fallback
       must wait for that request without starting another one. */
    if (!io->io_Device)
        return -1;
    BeginIO(io);
    if (io->io_Flags & IOF_QUICK)
        return io->io_Error;

    m->pending = TRUE;
    m->queued = TRUE;
    if (m68k_wait_timer(ctx, m))
        return io->io_Error;
    if (m->native != io || m->m68k != addr || m->lost_process_port)
        return IOERR_NOCMD;

    m68k_gil_release(ctx);
    io_wait_done(m, addr, io);
    m68k_gil_obtain(ctx);
    return io_collect(m, addr, io, mine);
}

/* The first collector clears waiting. The last caller releases the
   child's storage unless a new command already uses the same slot. Until
   then the submitter stays set, so that its exit still takes the hold. */
static void io_waiter_done(struct M68KEmuContext *ctx, struct M68KIoMap *m, ULONG addr)
{
    m->waiters--;
    if (!m->waiters && !m->queued)
        m->submitter = NULL;
    if (!m->waiters && m->m68k == addr && !m->waiting && !m->queued && !m->pending &&
        !m->lost_process_port)
        io_slot_done(ctx, m);
}

static BYTE io_do_bound(struct M68KEmuContext *ctx, struct M68KIoMap *m, ULONG addr)
{
    struct IORequest *io = m->native;

    if (!io_prepare(ctx, m, IOF_QUICK))
        return io->io_Error;
    if (m->kind == DEV_AUDIO)
    {
        if (m->ownport)
            io_port_task(m->ownport, FindTask(NULL));
        /* Mark the slot before audio_begin(): a quick ADCMD_ALLOCATE or
           ADCMD_FREE goes to Paula, which can release the program lock. */
        m->waiting = TRUE;
        audio_begin(ctx, m, IOF_QUICK);
        if (m->native != io || m->m68k != addr)
            return IOERR_NOCMD;
        m68k_gil_release(ctx);
        io_wait_done(m, addr, io);
        m68k_gil_obtain(ctx);
        BOOL mine;
        BYTE err = io_collect(m, addr, io, &mine);
        if (m->native == io && m->m68k == addr)
        {
            io_own_port_done(m);
            m->queued = FALSE;
            if (m68k_task_removed(ctx))
            {
                m->result_pending = !m->audio_owner && m->pending;
                m->pending = FALSE;
            }
            else if (m->pending)
                m68k_ioreq_out(ctx, io);
            if (m->native == io && m->m68k == addr)
            {
                io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
                m->waiting = FALSE;
            }
        }
        return err;
    }
    /* A handler command can let go of the program lock. */
    if (input_request(ctx, m, IOF_QUICK))
        return m->native == io && m->m68k == addr && m->kind == DEV_INPUT ?
               io->io_Error : IOERR_NOCMD;

    if (m->ownport)
        io_port_task(m->ownport, FindTask(NULL));
    m->waiting = TRUE;
    BOOL mine = TRUE;
    BYTE err = io_do_request(ctx, m, &mine);
    if (mine && m->native == io && m->m68k == addr)
    {
        m->waiting = FALSE;
        if (m->kind == DEV_TIMER)
        {
            if (m->lost_process_port)
                return IOERR_NOCMD;
            io_own_port_done(m);
        }
        else
            /* A quick command is out of the device too. */
            io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        m->queued = FALSE;
        if (m68k_task_removed(ctx))
        {
            /* Only a timer request is marked pending here, unless it
               was quick. A peer's CheckIO that published the result
               has cleared the mark. */
            m->result_pending = m->pending || m->kind != DEV_TIMER || (io->io_Flags & IOF_QUICK);
            m->pending = FALSE;
        }
        else if (m->kind != DEV_TIMER || m->pending || (io->io_Flags & IOF_QUICK))
        {
            /* Synchronous clipboard I/O has no pending submission mark. */
            if (m->kind == DEV_CLIPBOARD)
                m->result_pending = TRUE;
            m68k_ioreq_out(ctx, io);
        }
    }
    return err;
}

/* exec -456: DoIO(A1) -> D0 error */
IPTR m68k_DoIO(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = M68KEmu_GetA(cpu, 1);
    struct M68KIoMap *m = io_submit_map(ctx, addr);
    BYTE err;

    if (!m)
        return (IPTR)(LONG)IOERR_NOCMD;
    m->waiters++;
    m->submitter = FindTask(NULL);
    err = io_do_bound(ctx, m, addr);
    io_waiter_done(ctx, m, addr);
    return (IPTR)(LONG)err;
}

/* exec -462: SendIO(A1) */
IPTR m68k_SendIO(struct M68KEmuContext *ctx, void *cpu)
{
    IPTR failure = 0;
    struct M68KIoMap *m = io_submit_async(ctx, M68KEmu_GetA(cpu, 1), &failure);
    if (!m) return failure;
    if (!io_prepare(ctx, m, 0))
        return 0;
    if (m->kind == DEV_AUDIO)
    {
        audio_begin(ctx, m, 0);
        return 0;
    }
    if (input_request(ctx, m, 0))
        return 0;
    m->pending = TRUE;
    m->queued = TRUE;
    m->submitter = FindTask(NULL);
    if (m->kind != DEV_CLIPBOARD)
        SendIO(m->native);
    else
    {
        m->native->io_Flags = 0;
        if (!clip_begin(ctx, m))
            return 0;
    }
    ctx->mem[m->m68k + IO_FLAGS] = m->native->io_Flags;
    /* console.device writes inline even when the reply is queued. */
    if (m->kind == DEV_CONSOLE && m->native->io_Command == CMD_WRITE)
        m68k_console_unit_out(ctx, m);
    return 0;
}

/* exec -468: CheckIO(A1) -> D0 ioRequest or NULL */
IPTR m68k_CheckIO(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KIoMap *m = io_find(ctx, M68KEmu_GetA(cpu, 1));
    if (!m || m->lost_process_port) return 0;
    if (m->audio_owner && (m->waiting || m->draining)) return 0;
    /* A handler control is not done until it posts its reply. */
    if (m->waiting && !m->queued && input_handler_command(m)) return 0;
    /* A quick clipboard request can still be inside the device. */
    if (m->kind == DEV_CLIPBOARD && m->draining) return 0;
    if (!CheckIO(m->native)) return 0;
    if (m->pending || (m->kind != DEV_AUDIO && (m->queued || m->result_pending)))
        m68k_ioreq_out(ctx, m->native);
    return m->m68k;
}

static BYTE io_wait_bound(struct M68KEmuContext *ctx, struct M68KIoMap *m, ULONG addr)
{
    if (m->audio_owner && audio_copy_done(m))
    {
        /* There is no reply to dequeue. Keep the copy safe from eviction
           and leave the program fields as they are, including a refusal. */
        m->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        return (BYTE)ctx->mem[m->m68k + IO_ERROR];
    }
    /* Exec does not wait for a quick request. While the device still runs
       one there is nothing to collect: its submitter takes the result. */
    if (m->kind == DEV_CLIPBOARD && m->draining && (m->native->io_Flags & IOF_QUICK))
        return (BYTE)ctx->mem[addr + IO_ERROR];
    /* OpenDevice and native collection can both leave an unlinked
       NT_REPLYMSG. CheckIO alone leaves queued set. A stopped waiter
       or a task-exit drain can leave just the native result. */
    if (!m->audio_owner && !m->pending && !m->queued && !m->waiting && !m->draining)
    {
        if (m->result_pending)
        {
            /* A stopped audio wait clears pending. Preserve the native
               return code without replaying Paula operations. */
            if (m->kind != DEV_AUDIO && !m68k_task_removed(ctx))
                m68k_ioreq_out(ctx, m->native);
            return m->native->io_Error;
        }
        return (BYTE)ctx->mem[addr + IO_ERROR];
    }

    if (m->refused || input_handler_command(m))
    {
        /* A handler control can still be waiting to post its reply. */
        if (!m->queued)
            return IOERR_NOCMD;
        BYTE err = WaitIO(m->native);
        m->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        m->queued = FALSE;
        m68k_ioreq_out(ctx, m->native);
        return err;
    }
    struct IORequest *io = m->native;
    m->waiting = TRUE;
    BOOL collected = m->kind == DEV_TIMER && m68k_wait_timer(ctx, m);
    if (m->native != io || m->m68k != addr)
        return IOERR_NOCMD;
    if (m->lost_process_port)
    {
        m->waiting = FALSE;
        return IOERR_NOCMD;
    }
    BOOL mine = TRUE;
    BYTE err = (collected) ? io->io_Error : io_wait(ctx, m, addr, &mine);
    if (mine && m->native == io && m->m68k == addr)
    {
        BOOL stopped = m68k_task_removed(ctx);
        /* A peer's DoIO() is neither pending nor queued. It can still be in
           the device, unless its reply has been collected. */
        const BOOL peer_doio = !m->queued && m->kind != DEV_AUDIO && m->kind != DEV_TIMER &&
                               io->io_Message.mn_Node.ln_Type == NT_FREEMSG;
        m->queued = FALSE;
        if (stopped)
        {
            /* Collection has happened, even though the stopped task skips
               copy-out. Another task's CheckIO can have published already. */
            m->result_pending = !m->audio_owner && (m->pending || peer_doio);
            m->pending = FALSE;
        }
        else if ((m->kind != DEV_AUDIO && m->kind != DEV_TIMER) || m->pending)
            m68k_ioreq_out(ctx, io);
        if (m->native == io && m->m68k == addr)
        {
            if (m->kind == DEV_AUDIO)
                io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
            /* With another type a DoIO() is still inside the device. It
               keeps the mark, so that nobody sends the request again.
               timer.device never drops the lock there. */
            const UBYTE type = io->io_Message.mn_Node.ln_Type;
            if (m->kind == DEV_TIMER || type == NT_FREEMSG || type == NT_REPLYMSG)
                m->waiting = FALSE;
        }
    }
    return err;
}

/* exec -474: WaitIO(A1) -> D0 error */
IPTR m68k_WaitIO(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG addr = M68KEmu_GetA(cpu, 1);
    struct M68KIoMap *m = io_find(ctx, addr);
    BYTE err;

    if (!m || m->lost_process_port || (m->kind == DEV_TIMER && m->waiting))
        return (IPTR)(LONG)IOERR_NOCMD;
    m->waiters++;
    err = io_wait_bound(ctx, m, addr);
    io_waiter_done(ctx, m, addr);
    return (IPTR)(LONG)err;
}

/* exec -480: AbortIO(A1) */
IPTR m68k_AbortIO(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KIoMap *m = io_find(ctx, M68KEmu_GetA(cpu, 1));
    /* A drain owns cancellation of its copy. A DoIO waiter alone
       still needs native AbortIO to wake it with the device's reply. */
    if (m && m->audio_owner && m->draining) return 0;
    /* A request retained on a departed Process port is not aborted here. */
    if (m && m->lost_process_port) return 0;
    /* only a request in flight: aborting an idle one is a no-op on AmigaOS;
       timer.device encodes UNIT_MICROHZ (0) as io_Unit == NULL */
    if (m && m->pending && (m->kind == DEV_AUDIO || m->kind == DEV_TIMER || m->native->io_Unit) &&
        !CheckIO(m->native))
        AbortIO(m->native);
    return 0;
}
