/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.
 */

/*
 * audio.device
 *
 * by Nexus Development 2003
 * coded by Emanuele Cesaroni
 *
 * $Id$
 */

#include "audio_intern.h"
#define DEBUG 0
#include <aros/debug.h>
#include <graphics/gfxbase.h>
#include <proto/dos.h>

/*
 * In CMD_WRITE when more than one bit is set is considered the lowest this keep fastly it.
 */
BYTE writechn[] =
{ 0, // 0000 - 0 // This combination is bad.
        0, // 0001 - 1
        1, // 0010 - 2
        0, // 0011 - 3
        2, // 0100 - 4
        0, // 0101 - 5
        1, // 0110 - 6
        0, // 0111 - 7
        3, // 1000 - 8
        0, // 1001 - 9
        1, // 1010 - 10
        0, // 1011 - 11
        2, // 1100 - 12
        0, // 1101 - 13
        1, // 1110 - 14
        0 // 1111 - 15
        };

#define AUDIO_CHANNELS 0x0f
#define CYCLE_FINISH (1 << 0)
#define CYCLE_PERVOL (1 << 1)
#define SEGMENTS_PER_SECOND 40 // An AHI write carries about 25 ms of a cycle.

static void abort_audio_reply(struct IOAudio *io);
static void UnitReWrite(EUNIT *unit);
static void audio_cycle_done(EUNIT *unit, ETASK *eta, BYTE error);
static void fold_pervol(void);

/* Keep the worker acknowledgement separate from the program's I/O reply. */
struct AudioControl
{
    struct IOAudio command;
    struct IOAudio *target;
    struct AudioAck ack;
    BOOL reply;
};

void InitAudioAck(struct AudioAck *ack)
{
    ack->task = FindTask(NULL);
    ack->signal = AllocSignal(-1);
    ack->done = FALSE;
}

void WaitAudioAck(struct AudioAck *ack)
{
    BYTE signal = ack->signal;
    BOOL done;

    do
    {
        /* Receive the private signal before returning its bit to Exec. */
        if (signal >= 0)
            Wait(1UL << signal);

        ObtainSemaphore(&emasys0.es_submitsem);
        done = ack->done;
        ReleaseSemaphore(&emasys0.es_submitsem);

        /* DOS Delay uses a timer request and also works from an Exec task. */
        if (!done && signal < 0)
            Delay(1);
    } while (!done);
    FreeSignal(signal);
}

void SignalAudioAck(struct AudioAck *ack)
{
    ObtainSemaphore(&emasys0.es_submitsem);
    ack->done = TRUE;
    if (ack->signal >= 0)
        Signal(ack->task, 1UL << ack->signal);
    /* No further access to the caller's exchange after releasing the lock. */
    ReleaseSemaphore(&emasys0.es_submitsem);
}

/* A synchronous callback on the worker can deadlock waiting for its own command.
 * Keep early WRITE callbacks in the submitter, like CLEAR and UPDATE replies.
 */
static void reply_incoming_write(struct AudioControl *control)
{
    struct IORequest *io = &control->target->ioa_Request;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;

    if (!(io->io_Flags & IOF_QUICK))
    {
        if (port && (port->mp_Flags & PF_ACTION) == PA_CALL)
            control->reply = TRUE;
        else
            ReplyMsg(&io->io_Message);
    }
}

static UBYTE audio_mask(const struct IOAudio *audio)
{
    return (IPTR)audio->ioa_Request.io_Unit & AUDIO_CHANNELS;
}

static void set_audio_mask(struct IOAudio *audio, UBYTE mask)
{
    audio->ioa_Request.io_Unit = (struct Unit *)(IPTR)mask;
}

static UBYTE owned_channels(const struct IOAudio *audio, ETASK *eta)
{
    UBYTE mask = audio_mask(audio), owned = 0;

    for (unsigned ch = 0; ch < 4; ch++)
        if ((mask & (1 << ch)) && audio->ioa_AllocKey &&
            eta->et_units[ch]->eu_allockey == audio->ioa_AllocKey)
            owned |= 1 << ch;
    return owned;
}

static void reply_audio_command(struct IOAudio *audio)
{
    if (!(audio->ioa_Request.io_Flags & IOF_QUICK))
        ReplyMsg(&audio->ioa_Request.io_Message);
}

static UBYTE locked_channels(ETASK *eta)
{
    UBYTE mask = eta->et_heldlocks;

    for (struct Node *node = eta->et_locklist.lh_Head; node->ln_Succ; node = node->ln_Succ)
        mask |= audio_mask((struct IOAudio *)node);
    return mask;
}

static void notify_audio_locks(ETASK *eta, UBYTE mask)
{
    struct Node *node, *next;

    for (node = eta->et_locklist.lh_Head; (next = node->ln_Succ); node = next)
    {
        struct IOAudio *lock = (struct IOAudio *)node;
        UBYTE threatened = audio_mask(lock) & mask;

        if (!threatened)
            continue;
        /* A reply releases the request. The channels stay locked until FREE. */
        eta->et_heldlocks |= audio_mask(lock);
        Remove(node);
        lock->ioa_Request.io_Error = ADIOERR_CHANNELSTOLEN;
        ReplyMsg(&lock->ioa_Request.io_Message);
    }
}

static void release_audio_locks(ETASK *eta, UBYTE mask)
{
    struct Node *node, *next;

    eta->et_heldlocks &= ~mask;
    for (node = eta->et_locklist.lh_Head; (next = node->ln_Succ); node = next)
    {
        struct IOAudio *lock = (struct IOAudio *)node;
        UBYTE remaining = audio_mask(lock) & ~mask;

        set_audio_mask(lock, remaining);
        if (!remaining)
        {
            Remove(node);
            ReplyMsg(&lock->ioa_Request.io_Message);
        }
    }
}

static void allocate_channels(struct IOAudio *audio, ETASK *eta, UBYTE mask)
{
    BYTE priority = audio->ioa_Request.io_Message.mn_Node.ln_Pri;

    if (!audio->ioa_AllocKey)
    {
        if (!eta->et_key)
            ++eta->et_key;
        audio->ioa_AllocKey = eta->et_key++;
    }
    for (unsigned ch = 0; ch < 4; ch++)
    {
        if (!(mask & (1 << ch)))
            continue;
        ResetUnit(eta->et_units[ch]);
        eta->et_units[ch]->eu_allockey = audio->ioa_AllocKey;
        eta->et_units[ch]->eu_pri = priority;
    }
    eta->et_unitmask |= mask;
    set_audio_mask(audio, mask);
    audio->ioa_Request.io_Error = 0;
}

static BOOL AllocateProc(struct IOAudio *audio, ETASK *eta)
{
    struct IORequest *io = &audio->ioa_Request;
    ULONG count = audio->ioa_Length < 16 ? audio->ioa_Length : 16;
    UBYTE available = AUDIO_CHANNELS & ~eta->et_unitmask;
    UBYTE eligible = available, chosen = 0, blocked;
    BYTE priority = io->io_Message.mn_Node.ln_Pri, best = priority;

    if (!count)
    {
        allocate_channels(audio, eta, 0);
        return TRUE;
    }
    if (!audio->ioa_Data)
    {
        set_audio_mask(audio, 0);
        io->io_Error = IOERR_BADADDRESS;
        return TRUE;
    }
    for (unsigned i = 0; i < count; i++)
    {
        UBYTE mask = audio->ioa_Data[i];

        if ((mask & available) == mask)
        {
            allocate_channels(audio, eta, mask);
            return TRUE;
        }
    }
    for (unsigned ch = 0; ch < 4; ch++)
        if (eta->et_units[ch]->eu_pri < priority)
            eligible |= 1 << ch;
    for (unsigned i = 0; i < count; i++)
    {
        UBYTE mask = audio->ioa_Data[i];
        BYTE highest = ADALLOC_MINPREC;

        if ((mask & eligible) != mask)
            continue;
        for (unsigned ch = 0; ch < 4; ch++)
            if ((mask & eta->et_unitmask & (1 << ch)) &&
                eta->et_units[ch]->eu_pri > highest)
                highest = eta->et_units[ch]->eu_pri;
        if (highest < best)
        {
            chosen = mask;
            best = highest;
        }
    }

    blocked = chosen ? chosen & locked_channels(eta) : 0;
    if (chosen && !blocked)
    {
        allocate_channels(audio, eta, chosen);
        return TRUE;
    }
    set_audio_mask(audio, 0);
    io->io_Error = ADIOERR_ALLOCFAILED;
    if (blocked)
        notify_audio_locks(eta, blocked);
    if (io->io_Flags & ADIOF_NOWAIT)
        return TRUE;

    io->io_Flags &= ~IOF_QUICK;
    AddTail(&eta->et_allocatelist, &io->io_Message.mn_Node);
    eta->et_allocated++;
    return FALSE;
}

static void _ADCMD_ALLOCATE(struct IOAudio *audioio, ETASK *eta)
{
    if (AllocateProc(audioio, eta))
        reply_audio_command(audioio);
}

/*
 *
 *  UnitCopyData
 * --------------
 *
 * Copies the data from the audio to the unit fields. This is a pre-cached system as the original audio.device used to do.
 *
 */

static void UnitCopyData(EUNIT *unit, struct IOAudio *audioio)
{
    ULONG period;
    if (audioio->ioa_Length > 131072)
    {
        unit->eu_len = 131072;
    }
    else
    {
        if (audioio->ioa_Length < 2)
        {
            unit->eu_len = 2;
        }
        else
        {
            unit->eu_len = audioio->ioa_Length;
        }
    }

    if ((period = audioio->ioa_Period) < 124)
        period = 124;

    unit->eu_data = audioio->ioa_Data;
    unit->eu_cycles = audioio->ioa_Cycles;

    if (audioio->ioa_Request.io_Flags & ADIOF_PERVOL)
    {
        unit->eu_volume = audioio->ioa_Volume * 1024;
        //unit->eu_freq = unit->eu_clock / ((ULONG) audioio->ioa_Period);
        unit->eu_freq = unit->eu_clock / period;
    }

    unit->eu_audioio = audioio;
    //audioio->ioa_Request.io_Flags &= ~IOF_QUICK; // This will be outputted surely so treat it as async.

}

/*
 *
 *  UnitAHIPerVol
 * ---------------
 *
 * Do the necessary procedures to change on the fly period and volume into an unit.
 *
 */

static void UnitAHIPerVol(EUNIT *unit, UWORD period, UWORD volume)
{
    unit->eu_freq = unit->eu_clock / (period < 124 ? 124 : period);
    unit->eu_volume = volume * 1024;
    unit->eu_repfreq = unit->eu_freq;
    unit->eu_repvolume = unit->eu_volume;
}

static struct AHIRequest *segment_request(EUNIT *unit, UBYTE slot)
{
    return slot ? &unit->eu_ahilink : &unit->eu_ahireq;
}

/*
 * A cycle plays as a chain of AHI writes, each linked to the one before
 * it, so period and volume changes are heard within a segment or two and
 * the next cycle follows without a gap. At most two writes are in flight:
 * the one playing and the one queued behind it.
 *
 * ahi.device arms one successor for a voice and takes the next write only
 * after its mixing pass, which is 1/50 s for a device unit. A segment has
 * to outlast a pass: when two segments end inside one pass the voice has
 * nothing left to play, and the rest of the pass is silence.
 */

static BOOL UnitQueueSegment(EUNIT *unit)
{
    struct AHIRequest *ahi, *link = NULL;
    ULONG start = unit->eu_offset, length = unit->eu_replen - start, segment;
    UBYTE slot;

    if (!unit->eu_usingme || (unit->eu_status & UNIT_STOP) || unit->eu_segments == 2)
        return FALSE;
    if (!unit->eu_segments)
        unit->eu_seghead = 0;
    else if (!start && ((unit->eu_cycleflags & CYCLE_FINISH) ||
                        (unit->eu_savecycles && unit->eu_actcycles <= 1)))
        return FALSE; // The cycle playing is the last one.
    if (!start)
        fold_pervol();
    if (!start && (unit->eu_cycleflags & CYCLE_PERVOL))
    {
        unit->eu_cycleflags &= ~CYCLE_PERVOL;
        UnitAHIPerVol(unit, unit->eu_nextperiod, unit->eu_nextvolume);
    }
    segment = unit->eu_repfreq / SEGMENTS_PER_SECOND;
    if (segment && length >= segment + segment / 2)
        length = segment; // A shorter tail stays with the segment before it.

    slot = (unit->eu_seghead + unit->eu_segments) & 1;
    if (unit->eu_segments)
        link = segment_request(unit, unit->eu_seghead);
    ahi = segment_request(unit, slot);
    ahi->ahir_Std.io_Data = unit->eu_repdata + start;
    ahi->ahir_Std.io_Length = length;
    ahi->ahir_Std.io_Actual = 0;
    ahi->ahir_Std.io_Offset = 0;
    ahi->ahir_Std.io_Flags = 0;
    ahi->ahir_Link = link;
    ahi->ahir_Frequency = unit->eu_repfreq;
    ahi->ahir_Volume = unit->eu_repvolume;
    unit->eu_segstart[slot] = start;
    unit->eu_segend[slot] = start + length;
    unit->eu_offset = start + length < unit->eu_replen ? start + length : 0;
    unit->eu_segments++;
    BeginIO((struct IORequest *)ahi);
    return TRUE;
}

static void UnitInitRepAhi(EUNIT *unit)
{
    while (UnitQueueSegment(unit))
        ;
}

static void UnitInitAhi(EUNIT *unit)
{
    struct IOAudio *audio = unit->eu_audioio;

    unit->eu_usingme = audio;
    unit->eu_audioio = NULL;
    unit->eu_actcycles = unit->eu_cycles;
    unit->eu_savecycles = unit->eu_cycles;
    unit->eu_repdata = unit->eu_data;
    unit->eu_replen = unit->eu_len;
    unit->eu_repfreq = unit->eu_freq;
    unit->eu_repvolume = unit->eu_volume;
    unit->eu_offset = 0;
    UnitInitRepAhi(unit);
    if (audio->ioa_Request.io_Flags & ADIOF_WRITEMESSAGE)
        ReplyMsg(&audio->ioa_WriteMsg);
}

/*
 *  FlushUnit
 * -----------
 *
 * Flushes an eaudio.device unit. So:
 * 1) Aborts the running audio wave.
 * 2) Get all the CMD_WRITE in list waiting repling them to their task with IOERR_ABORTED.
 * 3) Returns all the waitcycles in waitcyclelist with IOERR_ABORTED.
 *
 * ?? The running IOAudio must be replied??
 *
 */

static void abort_audio_reply(struct IOAudio *io)
{
    io->ioa_Request.io_Error = IOERR_ABORTED;
    ReplyMsg(&io->ioa_Request.io_Message);
}

static void abort_segments(EUNIT *unit)
{
    /* Abort the playing request first: AHI then ends the one linked to it. */
    for (UBYTE n = 0; n < 2; n++)
    {
        struct IORequest *ahi = (struct IORequest *)segment_request(unit, unit->eu_seghead ^ n);
        UBYTE type = ahi->io_Message.mn_Node.ln_Type;

        if (type == NT_MESSAGE || type == NT_REPLYMSG)
        {
            if (!CheckIO(ahi))
                AbortIO(ahi);
            WaitIO(ahi);
        }
        ahi->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    }
}

static void stop_audio_write(EUNIT *unit)
{
    abort_segments(unit);
    unit->eu_segments = 0;
}

static EUNIT *segment_unit(ETASK *eta, struct AHIRequest *ahi)
{
    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = eta->et_units[ch];

        if (ahi == &unit->eu_ahireq || ahi == &unit->eu_ahilink)
            return unit;
    }
    return NULL;
}

static void abort_audio_waiters(EUNIT *unit)
{
    struct IOAudio *wait;

    while ((wait = (struct IOAudio *)RemHead(&unit->eu_waitcyclelist)))
        abort_audio_reply(wait);
}

VOID FlushUnit(EUNIT *unit)
{
    struct IOAudio *io;
    struct AudioControl *control;

    if ((io = unit->eu_usingme))
    {
        if (!(unit->eu_status & UNIT_STOP))
            stop_audio_write(unit);
        unit->eu_usingme = NULL;
        abort_audio_reply(io);
    }
    if ((io = unit->eu_audioio))
    {
        unit->eu_audioio = NULL;
        abort_audio_reply(io);
    }
    while ((control = (struct AudioControl *)GetMsg(unit->eu_port)))
    {
        /* These submissions have yet to get their worker acknowledgement. */
        control->target->ioa_Request.io_Flags &= ~IOF_QUICK;
        control->target->ioa_Request.io_Error = IOERR_ABORTED;
        reply_incoming_write(control);
        SignalAudioAck(&control->ack);
    }
    while ((io = (struct IOAudio *)RemHead(&unit->eu_writewaitlist)))
        abort_audio_reply(io);
    unit->eu_cycleflags = 0;
    abort_audio_waiters(unit);
}

/*
 *
 * _CMD_RESET
 *
 */

static UBYTE command_channels(struct IOAudio *audio, ETASK *eta)
{
    UBYTE owned = owned_channels(audio, eta);

    audio->ioa_Request.io_Error = owned && owned == audio_mask(audio)
        ? 0 : ADIOERR_NOALLOCATION;
    set_audio_mask(audio, owned);
    return owned;
}

static void _CMD_RESET(struct IOAudio *audioio, ETASK *eta)
{
    UBYTE owned = command_channels(audioio, eta);

    for (unsigned ch = 0; ch < 4; ch++)
        if (owned & (1 << ch))
            ResetUnit(eta->et_units[ch]);
    reply_audio_command(audioio);
}

/*
 *  ResetUnit
 * -----------
 *
 * Does some procedures usefull to reset the unit, Called by CMD_RESET and other.
 *
 */

VOID ResetUnit(EUNIT *unit)
{
    FlushUnit(unit);
    unit->eu_status &= ~UNIT_STOP;
}

/*
 *
 *  ReAllocateUnits
 * -----------------
 *
 * This block try again to ADCMD_ALLOCATE some IOAUdio request which are waiting for channels. Actually it is called from
 * ADCMD_FREE or ADCMD_SETPREC.
 *
 * - Pay attention to the counter of the allocate in waiting if an abortio removes it the system collapses !!!!!!!!
 *
 */

static void ReAllocateUnits(ETASK *eta)
{
    struct IOAudio *wait;

    for (UWORD count = eta->et_allocated;
         count && (wait = (struct IOAudio *)RemHead(&eta->et_allocatelist)); count--)
    {
        eta->et_allocated--;
        if (AllocateProc(wait, eta))
            reply_audio_command(wait);
    }
}

/*
 * _ADCMD_FREE
 *
 * Frees some units then:
 * 1) See if other ADCMD_ALLOCATE are in waiting state.
 *
 */

VOID _ADCMD_FREE(struct IOAudio *audioio, ETASK *eta)
{
    UBYTE owned = command_channels(audioio, eta);

    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = eta->et_units[ch];

        if (!(owned & (1 << ch)))
            continue;
        ResetUnit(unit);
        unit->eu_allockey = 0;
        unit->eu_pri = ADALLOC_MINPREC;
    }
    eta->et_unitmask &= ~owned;
    release_audio_locks(eta, owned);
    reply_audio_command(audioio);
    if (owned)
        ReAllocateUnits(eta);
}

/*
 *
 * _CMD_WRITE
 *
 * Returns FALSE for a write that needs an immediate reply.
 */

BOOL _CMD_WRITE(struct IOAudio *audioio, ETASK *eta, EUNIT *unit)
{
    struct IORequest *io = &audioio->ioa_Request;

    (void)eta;
    if (!unit->eu_allockey || audioio->ioa_AllocKey != unit->eu_allockey ||
        !(audio_mask(audioio) & (1 << unit->eu_id)))
    {
        io->io_Unit = NULL;
        io->io_Error = ADIOERR_NOALLOCATION;
        return FALSE;
    }
    io->io_Error = 0;
    io->io_Flags &= ~IOF_QUICK;
    AddTail(&unit->eu_writewaitlist, &io->io_Message.mn_Node);
    UnitReWrite(unit);
    return TRUE;
}

/*
 *  process_UnitsCmd
 * ------------------
 *
 * Processes all the commands which interacts with all the units.
 *
 */

static BOOL send_audio_control(UWORD command, struct IOAudio *target, int channel, BOOL closing)
{
    struct AudioControl control = { 0 };
    BOOL queued = FALSE;

    control.command.ioa_Request.io_Command = command;
    control.target = target;
    InitAudioAck(&control.ack);
    ObtainSemaphore(&emasys0.es_submitsem);
    /* A submitter delayed past a reopen can reach the new worker. */
    if (closing || emasys0.es_accepting)
    {
        ETASK *eta = global_eta;
        struct MsgPort *port = (channel < 0) ? eta->et_portunits : eta->et_ports[channel];

        PutMsg(port, &control.command.ioa_Request.io_Message);
        queued = TRUE;
    }
    ReleaseSemaphore(&emasys0.es_submitsem);

    if (queued)
    {
        WaitAudioAck(&control.ack);
        if (control.reply)
            ReplyMsg(&target->ioa_Request.io_Message);
    }
    else
        FreeSignal(control.ack.signal);
    return queued;
}

static void reject_audio_command(struct IOAudio *target)
{
    target->ioa_Request.io_Error = IOERR_ABORTED;
    reply_audio_command(target);
}

static void audio_control(UWORD command, struct IOAudio *target)
{
    if (!send_audio_control(command, target, -1, FALSE))
        reject_audio_command(target);
}

static void wait_audio_cycle(struct IOAudio *audioio, ETASK *eta);
static void abort_audio_request(struct IOAudio *audioio, ETASK *eta);
static void lock_audio(struct IOAudio *audioio, ETASK *eta);
static void audio_cycle_command(struct IOAudio *audioio, ETASK *eta);
static void audio_transport(struct IOAudio *audioio, ETASK *eta);
static void _CMD_FLUSH(struct IOAudio *audioio, ETASK *eta);
static void _CMD_READ(struct IOAudio *audioio, ETASK *eta);
static void _ADCMD_SETPREC(struct IOAudio *audioio, ETASK *eta);

VOID process_UnitsCmd(struct IOAudio *command, ETASK *eta)
{
    struct AudioControl *control = (struct AudioControl *)command;

    switch (command->ioa_Request.io_Command)
    {
    case CMD_UPDATE:
        _CMD_UPDATE(control->target, eta);
        break;

    case CMD_CLEAR:
        _CMD_CLEAR(control->target, eta);
        break;

    case ADCMD_ALLOCATE:
        _ADCMD_ALLOCATE(control->target, eta);
        break;
    case ADCMD_FREE:
        _ADCMD_FREE(control->target, eta);
        break;
    case ADCMD_SETPREC:
        _ADCMD_SETPREC(control->target, eta);
        break;
    case CMD_READ:
        _CMD_READ(control->target, eta);
        break;
    case CMD_RESET:
        _CMD_RESET(control->target, eta);
        break;
    case CMD_FLUSH:
        _CMD_FLUSH(control->target, eta);
        break;
    case CMD_ABORTIO:
        abort_audio_request(control->target, eta);
        break;
    case ADCMD_WAITCYCLE:
        wait_audio_cycle(control->target, eta);
        break;
    case ADCMD_LOCK:
        lock_audio(control->target, eta);
        break;
    case ADCMD_FINISH:
    case ADCMD_PERVOL:
        audio_cycle_command(control->target, eta);
        break;
    case CMD_START:
    case CMD_STOP:
        audio_transport(control->target, eta);
        break;

    case CMD_CLOSE: // This is a my command.
        _CMD_CLOSE(eta);
        break;
    }

    SignalAudioAck(&control->ack);
}

/*
 * Period and volume changes already waiting on the worker port are applied
 * before a cycle starts, so its first segment carries them. Only the
 * ADCMD_PERVOL requests at the head of the port are handled, in order. The
 * first other command can end the write being started: it is held for the
 * main loop, which takes it before the port.
 */

static struct IOAudio *next_units_command(ETASK *eta)
{
    struct IOAudio *audio = eta->et_heldcmd;

    eta->et_heldcmd = NULL;
    return audio ? audio : (struct IOAudio *)GetMsg(eta->et_portunits);
}

static void fold_pervol(void)
{
    ETASK *eta = global_eta;
    struct IOAudio *audio;

    while (!eta->et_heldcmd && (audio = (struct IOAudio *)GetMsg(eta->et_portunits)))
    {
        if (audio->ioa_Request.io_Command == ADCMD_PERVOL)
            process_UnitsCmd(audio, eta);
        else
            eta->et_heldcmd = audio;
    }
}

/*
 *  free_ETask
 * ------------
 *
 * Frees the ETASK system, all ports, closes the device etc..
 *
 */

VOID free_ETask(ETASK *eta)
{
    CloseLibrary((struct Library*) eta->et_gfxbase);

    free_EUnit(eta, eta->et_units[3]); // Free the units.
    free_EUnit(eta, eta->et_units[2]);
    free_EUnit(eta, eta->et_units[1]);
    free_EUnit(eta, eta->et_units[0]);

    if (!CheckIO((struct IORequest *) eta->et_openahireq))
    {
        AbortIO((struct IORequest *) eta->et_openahireq);
    }

    CloseDevice((struct IORequest *) eta->et_openahireq);
    DeleteIORequest((struct IORequest *) eta->et_openahireq);
    DeleteMsgPort((struct MsgPort*) eta->et_portahi);
    DeleteMsgPort((struct MsgPort*) eta->et_portunits);
    DeleteMsgPort((struct MsgPort*) eta->et_portunit3);
    DeleteMsgPort((struct MsgPort*) eta->et_portunit2);
    DeleteMsgPort((struct MsgPort*) eta->et_portunit1);
    DeleteMsgPort((struct MsgPort*) eta->et_portunit0);
    enode_FreeNode((ENODE*) eta);
}

/*
 *  init_ETask
 * ------------
 *
 * Initilizes the new style of manage the problem, so it allocs the unique task structure with 4 msgports for audio channels, 1 ports
 * for manage requests for every channels, 4 structs for the units.
 *
 */

ETASK *init_ETask( VOID)
{
    ETASK *eta;

    if ((eta = (ETASK *) enode_AllocNode(sizeof(ETASK),
            (unsigned long int) FindTask(NULL))))
    {
        eta->et_key = 1;
        eta->et_unitmask = 0;
        eta->et_heldlocks = 0;
        eta->et_heldcmd = NULL;
        NewList(&eta->et_locklist);

        if ((eta->et_portunit0 = (struct MsgPort*) CreateMsgPort()))
        {
            if ((eta->et_portunit1 = (struct MsgPort*) CreateMsgPort()))
            {
                if ((eta->et_portunit2 = (struct MsgPort*) CreateMsgPort()))
                {
                    if ((eta->et_portunit3 = (struct MsgPort*) CreateMsgPort()))
                    {
                        if ((eta->et_portunits
                                = (struct MsgPort*) CreateMsgPort()))
                        {
                            if ((eta->et_portahi
                                    = (struct MsgPort*) CreateMsgPort()))
                            {
                                if ((eta->et_openahireq
                                        = (struct AHIRequest*) CreateIORequest(
                                                eta->et_portahi,
                                                sizeof(struct AHIRequest))))
                                {
                                    eta->et_openahireq->ahir_Version = 4;

                                    if (!(OpenDevice(
                                            "ahi.device",
                                            AHI_DEFAULT_UNIT,
                                            (struct IORequest*) eta->et_openahireq,
                                            0)))
                                    {
                                        if ((eta->et_gfxbase
                                                = (struct GfxBase*) OpenLibrary(
                                                        "graphics.library", 0L)))
                                        {
                                            if (eta->et_gfxbase->DisplayFlags
                                                    & PAL)
                                            {
                                                eta->et_clock = 3546895;
                                            }
                                            else
                                            {
                                                eta->et_clock = 3579545;
                                            }

                                            if ((eta->et_units[0] = init_EUnit(
                                                    eta, 1 << 0,
                                                    eta->et_portunit0)))
                                            {
                                                if ((eta->et_units[1]
                                                        = init_EUnit(
                                                                eta,
                                                                1 << 1,
                                                                eta->et_portunit1)))
                                                {
                                                    if ((eta->et_units[2]
                                                            = init_EUnit(
                                                                    eta,
                                                                    1 << 2,
                                                                    eta->et_portunit2)))
                                                    {
                                                        if ((eta->et_units[3]
                                                                = init_EUnit(
                                                                        eta,
                                                                        1 << 3,
                                                                        eta->et_portunit3)))
                                                        {
                                                            eta->et_ports[0]
                                                                    = eta->et_portunit0;
                                                            eta->et_ports[1]
                                                                    = eta->et_portunit1;
                                                            eta->et_ports[2]
                                                                    = eta->et_portunit2;
                                                            eta->et_ports[3]
                                                                    = eta->et_portunit3;
                                                            NewList(
                                                                    &eta->et_allocatelist); // The allocating waiting for.
                                                            eta->et_allocated
                                                                    = 0; // No one in list.

                                                            return eta;

                                                        }

                                                        free_EUnit(
                                                                eta,
                                                                eta->et_units[2]);
                                                    }

                                                    free_EUnit(eta,
                                                            eta->et_units[1]);
                                                }

                                                free_EUnit(eta,
                                                        eta->et_units[0]);
                                            }

                                            CloseLibrary(
                                                    (struct Library*) eta->et_gfxbase);
                                        }

                                        if (!(CheckIO(
                                                (struct IORequest*) eta->et_openahireq)))
                                        {
                                            AbortIO(
                                                    (struct IORequest*) eta->et_openahireq);
                                        }

                                        CloseDevice(
                                                (struct IORequest*) eta->et_openahireq);
                                    }

                                    DeleteIORequest(
                                            (struct IORequest *) eta->et_openahireq);
                                }

                                DeleteMsgPort((struct MsgPort*) eta->et_portahi);
                            }

                            DeleteMsgPort((struct MsgPort*) eta->et_portunits);
                        }

                        DeleteMsgPort((struct MsgPort*) eta->et_portunit3);
                    }

                    DeleteMsgPort((struct MsgPort*) eta->et_portunit2);
                }

                DeleteMsgPort((struct MsgPort*) eta->et_portunit1);
            }

            DeleteMsgPort((struct MsgPort*) eta->et_portunit0);
        }

        enode_FreeNode((ENODE*) eta);
    }

    return NULL;
}

/*
 *
 *  free_EUnit
 * ------------
 *
 * Deletes the unit.
 *
 */

VOID free_EUnit(ETASK *estruct, EUNIT *unit)
{
    D(
        if(IsListEmpty(&unit->eu_writewaitlist))
        {
            D(bug("NEWD: free_Unit() writewaitlist is empty (unit %d).\n", unit->eu_id));
        }
        else
        {
            D(bug("NEWD: free_Unit() writewaitlist is NOT empty (unit %d).\n", unit->eu_id));
        }

        if (IsListEmpty(&unit->eu_waitcyclelist))
        {
            D(bug("NEWD: free_Unit() waitcyclelist is empty (unit %d).\n", unit->eu_id));
        }
        else
        {
            D(bug("NEWD: free_Unit() waitcyclelist is NOT empty (unit %d).\n", unit->eu_id));
        }
    );

    if (!(CheckIO((struct IORequest *) &unit->eu_ahireq)))
    {
        AbortIO((struct IORequest *) &unit->eu_ahireq);
    }
    if (!(CheckIO((struct IORequest *) &unit->eu_ahilink)))
    {
        AbortIO((struct IORequest *) &unit->eu_ahilink);
    }

    DeleteIORequest((struct IORequest *) &unit->eu_ahireq);
}

/*
 *
 *  init_EUnit
 * ------------
 *
 * Initializes the unit block. The unit is just an iorequest to interact with AHI or TIMER device.
 *      Returns the unit or NULL if fails.
 *
 * >Syn
 * *unit = InitEUnit(*etask,channel,*msgport)
 */

EUNIT *init_EUnit(ETASK *estruct, UBYTE channel, struct MsgPort *myport)
{
    EUNIT *unit;

    if ((unit = (EUNIT*) CreateIORequest(estruct->et_portahi, sizeof(EUNIT))))
    {
        NewList(&unit->eu_writewaitlist); // All the ones under writing.
        NewList(&unit->eu_waitcyclelist); // All the ones under waitcycle.
        unit->eu_clock = estruct->et_clock;
        unit->eu_id = writechn[channel];
        unit->eu_port = myport;
        unit->eu_usingme = NULL;
        unit->eu_audioio = NULL;
        unit->eu_status = 0; // Status ready.
        unit->eu_ahireq.ahir_Std.io_Message.mn_Node.ln_Pri = 0;
        unit->eu_ahireq.ahir_Std.io_Command = CMD_WRITE;
        unit->eu_ahireq.ahir_Std.io_Offset = 0;
        unit->eu_ahireq.ahir_Type = AHIST_M8S;
        unit->eu_ahireq.ahir_Link = NULL;
        unit->eu_ahireq.ahir_Std.io_Message.mn_ReplyPort = estruct->et_portahi;
        unit->eu_ahireq.ahir_Std.io_Device
                = estruct->et_openahireq->ahir_Std.io_Device;
        unit->eu_ahireq.ahir_Std.io_Unit
                = estruct->et_openahireq->ahir_Std.io_Unit;

        if (channel & (1 << 1 | 1 << 2))
        {
            unit->eu_ahireq.ahir_Position = 0x10000; // right.
        }
        else
        {
            unit->eu_ahireq.ahir_Position = 0; // left.
        }
        unit->eu_ahilink = unit->eu_ahireq;

        return unit;
    }

    return NULL;
}

static void process_audio_writes(ETASK *eta, unsigned channel)
{
    EUNIT *unit = eta->et_units[channel];
    struct AudioControl *control;

    while ((control = (struct AudioControl *)GetMsg(unit->eu_port)))
    {
        if (!_CMD_WRITE(control->target, eta, unit))
            reply_incoming_write(control);
        SignalAudioAck(&control->ack);
    }
}

/*
 *  TaskBody
 * ----------
 *
 * The slave process main function.
 */

LONG TaskBody(void)
{
    ULONG waitsignal, signalset;
    struct IOAudio *ioaudioreq;
    ETASK *eta = init_ETask();
    EUNIT *unit;
    BOOL close = TRUE;

    /* Even a failed worker can exit before CreateNewProc returns to the opener. */
    __atomic_store_n(&ematsys0.ts_workeraddr, (IPTR)FindTask(NULL), __ATOMIC_RELEASE);
    global_eta = eta;
    if (eta)
        eta->et_slavetask = FindTask(NULL);
    SignalAudioAck(&ematsys0.ts_start);

    if (eta)
    {

        D(bug("NEWD: SLAVE PROCESS OPERATING.....\n"));

        waitsignal = (1 << eta->et_portunit0->mp_SigBit) | (1
                << eta->et_portunit1->mp_SigBit) | (1
                << eta->et_portunit2->mp_SigBit) | (1
                << eta->et_portunit3->mp_SigBit) | (1
                << eta->et_portunits->mp_SigBit) | (1
                << eta->et_portahi->mp_SigBit);

        while (close)
        {
            signalset = Wait(waitsignal);

            for (unsigned channel = 0; channel < 4; channel++)
                if (signalset & (1UL << eta->et_ports[channel]->mp_SigBit))
                    process_audio_writes(eta, channel);
            //--------------------------------------------------------------------------------------------------------------------------
            if (signalset & (1 << eta->et_portahi->mp_SigBit)) // AHI REPLY PORT.
            {
                struct AHIRequest *ahi;

                while ((ahi = (struct AHIRequest *)GetMsg(eta->et_portahi)))
                {
                    ahi->ahir_Std.io_Message.mn_Node.ln_Type = NT_FREEMSG;
                    if ((unit = segment_unit(eta, ahi)))
                        audio_cycle_done(unit, eta, ahi->ahir_Std.io_Error);
                }

            }
            //--------------------------------------------------------------------------------------------------------------------------
            if (eta->et_heldcmd || (signalset & (1 << eta->et_portunits->mp_SigBit))) // ALL THE PORTS.
            {
                while ((ioaudioreq = next_units_command(eta)))
                {
                    UWORD command = ioaudioreq->ioa_Request.io_Command;
                    process_UnitsCmd(ioaudioreq, eta);

                    if (command == CMD_CLOSE)
                    {
                        D(bug("NEWD: RECEIVED CLOSE\n"));
                        close = FALSE;
                        break;
                    }
                }
            }
            //--------------------------------------------------------------------------------------------------------------------------
        }
    }
    return 0;
}

static void UnitReWrite(EUNIT *unit)
{
    if (unit->eu_status & UNIT_STOP)
        return;

    if (!unit->eu_audioio)
        unit->eu_audioio = (struct IOAudio *)RemHead(&unit->eu_writewaitlist);
    if (!unit->eu_usingme && unit->eu_audioio)
    {
        UnitCopyData(unit, unit->eu_audioio);
        UnitInitAhi(unit);
        unit->eu_audioio = (struct IOAudio *)RemHead(&unit->eu_writewaitlist);
    }
}

static void lock_audio(struct IOAudio *audio, ETASK *eta)
{
    UBYTE owned = command_channels(audio, eta);

    if (!owned || audio->ioa_Request.io_Error)
    {
        set_audio_mask(audio, 0);
        reply_audio_command(audio);
        return;
    }
    audio->ioa_Request.io_Flags &= ~IOF_QUICK;
    AddTail(&eta->et_locklist, &audio->ioa_Request.io_Message.mn_Node);
}

void audio_LOCK(struct IOAudio *audioio)
{
    audio_control(ADCMD_LOCK, audioio);
}

void audio_FINISH(struct IOAudio *audioio)
{
    audio_control(ADCMD_FINISH, audioio);
}

void audio_PERVOL(struct IOAudio *audioio)
{
    audio_control(ADCMD_PERVOL, audioio);
}

static void complete_audio_write(EUNIT *unit, BYTE error)
{
    struct IOAudio *audio = unit->eu_usingme;

    unit->eu_usingme = NULL;
    unit->eu_cycleflags = 0;
    set_audio_mask(audio, 1 << unit->eu_id);
    audio->ioa_Request.io_Error = error;
    ReplyMsg(&audio->ioa_Request.io_Message);
}

static void audio_cycle_command(struct IOAudio *audio, ETASK *eta)
{
    struct IORequest *io = &audio->ioa_Request;
    UBYTE owned = command_channels(audio, eta);

    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = eta->et_units[ch];
        BOOL playing = unit->eu_usingme && !(unit->eu_status & UNIT_STOP);
        BOOL sync = playing && (io->io_Flags & ADIOF_SYNCCYCLE);

        if (!(owned & (1 << ch)))
            continue;
        if (io->io_Command == ADCMD_PERVOL)
        {
            if (sync)
            {
                unit->eu_nextperiod = audio->ioa_Period;
                unit->eu_nextvolume = audio->ioa_Volume;
                unit->eu_cycleflags |= CYCLE_PERVOL;
            }
            else
            {
                unit->eu_cycleflags &= ~CYCLE_PERVOL;
                UnitAHIPerVol(unit, audio->ioa_Period, audio->ioa_Volume);
            }
        }
        else if (sync)
            unit->eu_cycleflags |= CYCLE_FINISH;
        else if (unit->eu_usingme)
        {
            if (playing)
                stop_audio_write(unit);
            complete_audio_write(unit, IOERR_ABORTED);
            abort_audio_waiters(unit);
            UnitReWrite(unit);
        }
    }
    /* The command completes when accepted. Its effect can outlive the IOAudio. */
    reply_audio_command(audio);
}

/* The playing segment has completed. Only the last segment of a cycle ends it. */
static void audio_cycle_done(EUNIT *unit, ETASK *eta, BYTE error)
{
    UBYTE slot = unit->eu_seghead;

    if (!unit->eu_usingme || !unit->eu_segments)
        return;
    unit->eu_seghead ^= 1;
    unit->eu_segments--;
    if (error)
    {
        stop_audio_write(unit);
        complete_audio_write(unit, error);
        abort_audio_waiters(unit);
        UnitReWrite(unit);
        return;
    }
    if (unit->eu_segend[slot] == unit->eu_replen)
    {
        BOOL last = unit->eu_savecycles && --unit->eu_actcycles == 0;

        if (last || (unit->eu_cycleflags & CYCLE_FINISH))
        {
            /* A change for the next cycle still reaches the unit. */
            if (unit->eu_cycleflags & CYCLE_PERVOL)
                UnitAHIPerVol(unit, unit->eu_nextperiod, unit->eu_nextvolume);
            complete_audio_write(unit, last ? 0 : IOERR_ABORTED);
        }
        ReplyWaitCycles(unit, eta);
        if (!unit->eu_usingme)
        {
            /* ADIOF_SYNCCYCLE FINISH can leave the next cycle queued. */
            stop_audio_write(unit);
            UnitReWrite(unit);
            return;
        }
    }
    UnitInitRepAhi(unit);
}

/*
 *  ReplyWaitCycles
 * -----------------
 *
 * Scans the waitcyclelist and if there are some IOAudio waiting for the end of the wave it reply them to their tasks.
 *
 */

VOID ReplyWaitCycles(EUNIT *unit, ETASK *eta)
{
    struct IOAudio *waitio;

    while ((waitio = (struct IOAudio*) RemHead(&unit->eu_waitcyclelist)))
    {
        D(bug("NEWD: ReplyWaitCycles(): Found IOAuido (%x) in waitcyclelist, now i reply it.\n",
            waitio));

        ReplyMsg(&waitio->ioa_Request.io_Message);
    }
}

/*
 *
 * ADCMD_WAITCYCLE
 *
 */

void audio_WAITCYCLE(struct IOAudio *audioio)
{
    audio_control(ADCMD_WAITCYCLE, audioio);
}

static void wait_audio_cycle(struct IOAudio *audioio, ETASK *eta)
{
    struct IORequest *io = &audioio->ioa_Request;
    UBYTE mask = (IPTR)io->io_Unit & 15;
    EUNIT *channel = mask ? eta->et_units[writechn[mask]] : NULL;

    io->io_Unit = NULL;
    io->io_Error = ADIOERR_NOALLOCATION;
    if (channel && channel->eu_allockey && channel->eu_allockey == audioio->ioa_AllocKey)
    {
        io->io_Error = 0;
        if (channel->eu_usingme && !(channel->eu_status & UNIT_STOP))
        {
            io->io_Unit = (struct Unit *)(IPTR)(1 << channel->eu_id);
            io->io_Flags &= ~IOF_QUICK;
            AddTail(&channel->eu_waitcyclelist, &io->io_Message.mn_Node);
            return;
        }
    }
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);
}

static void audio_transport(struct IOAudio *audio, ETASK *eta)
{
    UBYTE owned = command_channels(audio, eta);
    BOOL start = audio->ioa_Request.io_Command == CMD_START;

    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = eta->et_units[ch];
        BOOL stopped = (unit->eu_status & UNIT_STOP) != 0;

        if (!(owned & (1 << ch)) || start != stopped)
            continue;
        if (start)
        {
            unit->eu_status &= ~UNIT_STOP;
            if (unit->eu_usingme)
                UnitInitRepAhi(unit);
            UnitReWrite(unit);
        }
        else
        {
            unit->eu_status |= UNIT_STOP;
            abort_segments(unit);
            /* Account for the segments that completed, then keep the position. */
            while (unit->eu_usingme && unit->eu_segments)
            {
                UBYTE slot = unit->eu_seghead;
                struct IOStdReq *ahi = &segment_request(unit, slot)->ahir_Std;
                ULONG actual = 0;

                /* AHI v6 reports the byte position on AbortIO. */
                if (unit->eu_ahireq.ahir_Std.io_Device->dd_Library.lib_Version >= 6)
                    actual = ahi->io_Actual;
                if (ahi->io_Error == IOERR_ABORTED &&
                    actual < unit->eu_segend[slot] - unit->eu_segstart[slot])
                {
                    unit->eu_offset = unit->eu_segstart[slot] + actual;
                    unit->eu_segments = 0;
                }
                else
                    audio_cycle_done(unit, eta,
                                     ahi->io_Error == IOERR_ABORTED ? 0 : ahi->io_Error);
            }
        }
    }
    reply_audio_command(audio);
}

void audio_START(struct IOAudio *audioio)
{
    audio_control(CMD_START, audioio);
}

void audio_STOP(struct IOAudio *audioio)
{
    audio_control(CMD_STOP, audioio);
}

/*
 *
 * CMD_READ
 *
 */

void audio_READ(struct IOAudio *audioio)
{
    audio_control(CMD_READ, audioio);
}

static void _CMD_READ(struct IOAudio *audioio, ETASK *eta)
{
    UBYTE mask = audio_mask(audioio);
    EUNIT *unit = mask ? eta->et_units[writechn[mask]] : NULL;

    audioio->ioa_Data = NULL;
    if (unit && unit->eu_allockey && unit->eu_allockey == audioio->ioa_AllocKey)
    {
        set_audio_mask(audioio, 1 << unit->eu_id);
        audioio->ioa_Request.io_Error = 0;
        if (!(unit->eu_status & UNIT_STOP))
            audioio->ioa_Data = (UBYTE *)unit->eu_usingme;
    }
    else
    {
        set_audio_mask(audioio, 0);
        audioio->ioa_Request.io_Error = ADIOERR_NOALLOCATION;
    }
    reply_audio_command(audioio);
}

/*
 * CMD_RESET
 */

void audio_RESET(struct IOAudio *audioio)
{
    audio_control(CMD_RESET, audioio);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/*
 *
 * ADCMD_FREE
 *
 */

void audio_FREE(struct IOAudio *audioio)
{
    audio_control(ADCMD_FREE, audioio);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/*
 *
 * _CMD_FLUSH
 *
 */

static void _CMD_FLUSH(struct IOAudio *audioio, ETASK *eta)
{
    UBYTE owned = command_channels(audioio, eta);

    for (unsigned ch = 0; ch < 4; ch++)
        if (owned & (1 << ch))
            FlushUnit(eta->et_units[ch]);
    reply_audio_command(audioio);
}

/*
 *
 * CMD_FLUSH
 *
 */

void audio_FLUSH(struct IOAudio *audioio)
{
    audio_control(CMD_FLUSH, audioio);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/*
 *
 * ADCMD_ALLOCATE
 *
 */

void audio_ALLOCATE(struct IOAudio *audioio)
{
    audio_control(ADCMD_ALLOCATE, audioio);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/*
 *
 * CMD_WRITE
 *
 */

void audio_WRITE(struct IOAudio *audioio)
{
    UBYTE unit, chan; // For the CMD_WRITE only one unit accepted.

    D(bug("NEWDD: Received ADCMD_WRITE from task %x\n", FindTask(NULL)));

    unit = (IPTR) audioio->ioa_Request.io_Unit;
    chan = writechn[unit & 15];

    if (!send_audio_control(CMD_WRITE, audioio, chan, FALSE))
        reject_audio_command(audioio);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


static BOOL abort_unit_write(struct IOAudio *audioio, EUNIT *unit)
{
    if (unit->eu_audioio == audioio)
    {
        unit->eu_audioio = NULL;
        return TRUE;
    }
    if (unit->eu_usingme == audioio)
    {
        if (!(unit->eu_status & UNIT_STOP))
            stop_audio_write(unit);
        unit->eu_usingme = NULL;
        unit->eu_cycleflags = 0;
        abort_audio_waiters(unit);
        return TRUE;
    }
    return FALSE;
}

static BOOL unlink_audio_request(struct List *list, struct IOAudio *audioio)
{
    struct Node *target = &audioio->ioa_Request.io_Message.mn_Node;

    for (struct Node *node = list->lh_Head; node->ln_Succ; node = node->ln_Succ)
        if (node == target)
        {
            Remove(node);
            return TRUE;
        }
    return FALSE;
}

static void abort_audio_request(struct IOAudio *audioio, ETASK *eta)
{
    if (CheckIO(&audioio->ioa_Request))
        return;

    for (int ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = eta->et_units[ch];

        if (abort_unit_write(audioio, unit))
        {
            abort_audio_reply(audioio);
            if (!(unit->eu_status & UNIT_STOP))
                UnitReWrite(unit);
            return;
        }
        if (unlink_audio_request(&unit->eu_writewaitlist, audioio) ||
            unlink_audio_request(&unit->eu_waitcyclelist, audioio))
        {
            abort_audio_reply(audioio);
            return;
        }
    }
    if (unlink_audio_request(&eta->et_locklist, audioio))
    {
        /* Abort the notification. FREE still owns allocation and lock teardown. */
        eta->et_heldlocks |= audio_mask(audioio);
        abort_audio_reply(audioio);
    }
    else if (unlink_audio_request(&eta->et_allocatelist, audioio))
    {
        eta->et_allocated--;
        abort_audio_reply(audioio);
    }
}

LONG audio_ABORTIO(struct IOAudio *audioio)
{
    return (send_audio_control(CMD_ABORTIO, audioio, -1, FALSE)) ? 0 : IOERR_ABORTED;
}

/*
 *
 * _CMD_CLOSE
 *
 */

VOID _CMD_CLOSE(ETASK *eta)
{
    D(bug("NEWD: SLAVE PROCESS OPERATING END by CMD_CLOSE\n"));

    struct IOAudio *pending;

    for (unsigned ch = 0; ch < 4; ch++)
        FlushUnit(eta->et_units[ch]);
    while ((pending = (struct IOAudio *)RemHead(&eta->et_locklist)))
        abort_audio_reply(pending);
    while ((pending = (struct IOAudio *)RemHead(&eta->et_allocatelist)))
        abort_audio_reply(pending);
    free_ETask(eta);
}

void audio_CloseChannels(struct IOAudio *audioio)
{
    send_audio_control(ADCMD_FREE, audioio, -1, TRUE);
}

/*
 *
 * CMD_CLOSE
 *
 */

VOID audio_CLOSE(void)
{
    send_audio_control(CMD_CLOSE, NULL, -1, TRUE);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/*
 *
 * _CMD_CLEAR
 *
 */

VOID _CMD_CLEAR(struct IOAudio *audioio, ETASK *eta)
{
    BYTE unit, chan, final = 0;
    EUNIT *channel;
    UBYTE error = IONOERROR;

    D(bug("NEWD: Arrived CMD_CLEAR from IOAudio (%x), unit(%d)\n", audioio,
            audioio->ioa_Request.io_Unit));

    if ((unit = (((IPTR) audioio->ioa_Request.io_Unit) & 15)))
    {
        do
        {
            chan = writechn[unit]; // Get the lowest channel.
            channel = eta->et_units[chan];

            if (channel->eu_allockey == audioio->ioa_AllocKey)
            {
                final |= 1 << chan; // Ok for this unit the command is successful.
            }
            else
            {
                error = ADIOERR_NOALLOCATION;
            }

            unit &= ~(1 << chan);
        } while (unit);
    }
    else
    {
        error = ADIOERR_NOALLOCATION;
    }

    audioio->ioa_Request.io_Unit = (struct Unit*) (IPTR) final;
    audioio->ioa_Request.io_Error = error;
}

/*
 *
 * CMD_CLEAR
 *
 */

void audio_CLEAR(struct IOAudio *audioio)
{
    if (!send_audio_control(CMD_CLEAR, audioio, -1, FALSE))
        audioio->ioa_Request.io_Error = IOERR_ABORTED;

    if ((audioio->ioa_Request.io_Flags & IOF_QUICK) == 0)
    {
        ReplyMsg(&audioio->ioa_Request.io_Message);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/*
 *
 * _CMD_UPDATE
 *
 */

VOID _CMD_UPDATE(struct IOAudio *audioio, ETASK *eta)
{
    BYTE unit, chan, final = 0;
    EUNIT *channel;
    UBYTE error = IONOERROR;

    D(bug("NEWD: Arrived CMD_UPDATE from IOAudio (%x), unit(%d)\n", audioio,
            audioio->ioa_Request.io_Unit));

    if ((unit = (((IPTR) audioio->ioa_Request.io_Unit) & 15)))
    {
        do
        {
            chan = writechn[unit]; // Get the lowest channel.
            channel = eta->et_units[chan];

            if (channel->eu_allockey == audioio->ioa_AllocKey)
            {
                final |= 1 << chan; // Ok for this unit the command is successful.
            }
            else
            {
                error = ADIOERR_NOALLOCATION;
            }

            unit &= ~(1 << chan);
        } while (unit);
    }
    else
    {
        error = ADIOERR_NOALLOCATION;
    }

    audioio->ioa_Request.io_Unit = (struct Unit*) (IPTR) final;
    audioio->ioa_Request.io_Error = error;
}

/*
 *
 * CMD_UPDATE
 *
 */

void audio_UPDATE(struct IOAudio *audioio)
{
    if (!send_audio_control(CMD_UPDATE, audioio, -1, FALSE))
        audioio->ioa_Request.io_Error = IOERR_ABORTED;

    if ((audioio->ioa_Request.io_Flags & IOF_QUICK) == 0)
    {
        ReplyMsg(&audioio->ioa_Request.io_Message);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


/*
 *
 * _ADCMD_SETPREC
 *
 */

static void _ADCMD_SETPREC(struct IOAudio *audioio, ETASK *eta)
{
    UBYTE owned = command_channels(audioio, eta);
    BYTE priority = audioio->ioa_Request.io_Message.mn_Node.ln_Pri;

    for (unsigned ch = 0; ch < 4; ch++)
        if (owned & (1 << ch))
            eta->et_units[ch]->eu_pri = priority;
    reply_audio_command(audioio);
    if (owned)
        ReAllocateUnits(eta);
}

/*
 *
 * ADCMD_SETPREC
 *
 */

void audio_SETPREC(struct IOAudio *audioio)
{
    audio_control(ADCMD_SETPREC, audioio);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
