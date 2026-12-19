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
#include <exec/memory.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include <string.h>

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
#define AUDIO_MIN_PERIOD 124
#define AUDIO_PAL_CLOCK 3546895
#define AUDIO_NTSC_CLOCK 3579545
#define AUDIO_MAX_LENGTH 131072

/* Keep the worker acknowledgement separate from the program's I/O reply. */
struct AudioControl
{
    struct Message message;
    struct IOAudio *target;
    struct AudioAck ack;
    UQUAD frame, stamp;
    UWORD command;
    BOOL closing, reply, deferred;
};

static BYTE collect_mix_replies(ETASK *eta, UQUAD *fault_frame);
static void fill_mix_slots(ETASK *eta, BOOL closing);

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

static UQUAD audio_now(const ETASK *eta)
{
    struct Device *TimerBase = eta->et_timerbase;
    struct timeval now;

    GetUpTime(&now);
    return (UQUAD)now.tv_secs * AUDIO_US_PER_SEC + now.tv_micro;
}

/* Called under es_submitsem. Keep the fractional frame when moving the anchor. */
static UQUAD stamp_audio_clock(ETASK *eta, UQUAD now)
{
    UQUAD elapsed = now - eta->et_clock_time;
    UQUAD fraction = (elapsed % AUDIO_CLOCK_SCALE) * eta->et_clock_rate + eta->et_clock_frac;

    eta->et_clock_frame += (elapsed / AUDIO_CLOCK_SCALE) * eta->et_clock_rate
                        + fraction / AUDIO_CLOCK_SCALE;
    eta->et_clock_frac = fraction % AUDIO_CLOCK_SCALE;
    eta->et_clock_time = now;
    return eta->et_clock_frame;
}

/* The submitter holds es_submitsem from admission through PutMsg. */
static void queue_audio_control(ETASK *eta, struct AudioControl *control)
{
    control->stamp = audio_now(eta);
    control->frame = stamp_audio_clock(eta, control->stamp);
    PutMsg(eta->et_portunits, &control->message);
}

static BOOL send_audio_control(UWORD command, struct IOAudio *target, BOOL closing)
{
    struct AudioControl control = { .command = command, .target = target, .closing = closing };
    BOOL queued = FALSE;

    InitAudioAck(&control.ack);
    ObtainSemaphore(&emasys0.es_submitsem);
    /* A submitter delayed past a reopen can reach the new worker. */
    if (closing || emasys0.es_accepting)
    {
        queue_audio_control(global_eta, &control);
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

static UQUAD snapshot_audio_inbox(ETASK *eta, struct List *inbox, BYTE *error, UQUAD *fault_frame)
{
    struct Message *message;
    UQUAD frame;

    ObtainSemaphore(&emasys0.es_submitsem);
    while ((message = GetMsg(eta->et_portunits)))
        AddTail(inbox, &message->mn_Node);
    /* AHI replies have no timestamp. Order their observation with the ingress stamps. */
    *error = collect_mix_replies(eta, fault_frame);
    eta->et_fault_pending = *error != 0;
    frame = stamp_audio_clock(eta, audio_now(eta));
    ReleaseSemaphore(&emasys0.es_submitsem);
    return frame;
}

static void trace_audio_reply(const struct IOAudio *audio)
{
    D(bug("audio reply cmd=%u req=%p frame=%llu now=%llu error=%d\n",
          (unsigned)audio->ioa_Request.io_Command, (const void *)audio,
          (unsigned long long)global_eta->et_frame, (unsigned long long)audio_now(global_eta),
          audio->ioa_Request.io_Error));
    (void)audio;
}

static void reply_audio_error(struct IOAudio *audio, BYTE error)
{
    audio->ioa_Request.io_Error = error;
    trace_audio_reply(audio);
    ReplyMsg(&audio->ioa_Request.io_Message);
}

static void finish_audio_write(EUNIT *unit, BYTE error)
{
    struct IOAudio *audio = unit->eu_usingme;

    unit->eu_usingme = NULL;
    unit->eu_data = NULL;
    unit->eu_cycleflags = 0;
    audio->ioa_Request.io_Unit = (struct Unit *)(IPTR)(1 << unit->eu_id);
    reply_audio_error(audio, error);
}

static void observe_audio_channels(ETASK *eta, UBYTE mask)
{
    for (unsigned ch = 0; ch < 4; ch++)
        if (mask & (1 << ch))
            eta->et_units[ch].eu_join = FALSE;
}

static void reply_cycle_waiters(EUNIT *unit, BYTE error)
{
    struct IOAudio *wait;

    while ((wait = (struct IOAudio *)RemHead(&unit->eu_waitcyclelist)))
        reply_audio_error(wait, error);
}

static BOOL acknowledge_flushed_write(ETASK *eta, struct IOAudio *audio, BYTE error,
                                      BOOL queued)
{
    BOOL reply = queued && error == IOERR_ABORTED && !eta->et_fault;

    for (struct Node *node = eta->et_writeacks.lh_Head; node->ln_Succ; node = node->ln_Succ)
    {
        struct AudioControl *control = (struct AudioControl *)node;

        if (control->target != audio)
            continue;
        if (reply)
        {
            audio->ioa_Request.io_Error = error;
            trace_audio_reply(audio);
            control->reply = TRUE;
        }
        Remove(node);
        /* Signal each cancelled WRITE before the cancelling command posts its own reply. */
        SignalAudioAck(&control->ack);
        return reply;
    }
    return FALSE;
}

static void flush_audio_channel(ETASK *eta, EUNIT *unit, BYTE error)
{
    struct IOAudio *audio;

    unit->eu_join = FALSE;
    if (unit->eu_usingme)
    {
        acknowledge_flushed_write(eta, unit->eu_usingme, error, FALSE);
        finish_audio_write(unit, error);
    }
    while ((audio = (struct IOAudio *)RemHead(&unit->eu_writewaitlist)))
        if (!acknowledge_flushed_write(eta, audio, error, TRUE))
            reply_audio_error(audio, error);
    reply_cycle_waiters(unit, error);
}

static void ResetUnit(ETASK *eta, EUNIT *unit)
{
    flush_audio_channel(eta, unit, IOERR_ABORTED);
    unit->eu_status &= ~UNIT_STOP;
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
            eta->et_units[ch].eu_allockey == audio->ioa_AllocKey)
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
        observe_audio_channels(eta, audio_mask(lock));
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

static BOOL key_in_use(ETASK *eta, WORD key)
{
    for (unsigned ch = 0; ch < 4; ch++)
        if (eta->et_units[ch].eu_allockey == key)
            return TRUE;
    return FALSE;
}

static void allocate_channels(struct IOAudio *audio, ETASK *eta, UBYTE mask)
{
    BYTE priority = audio->ioa_Request.io_Message.mn_Node.ln_Pri;

    if (!audio->ioa_AllocKey)
    {
        do
            audio->ioa_AllocKey = (WORD)eta->et_key++;
        while (!audio->ioa_AllocKey || key_in_use(eta, audio->ioa_AllocKey));
    }
    for (unsigned ch = 0; ch < 4; ch++)
    {
        if (!(mask & (1 << ch)))
            continue;
        ResetUnit(eta, &eta->et_units[ch]);
        eta->et_units[ch].eu_allockey = audio->ioa_AllocKey;
        eta->et_units[ch].eu_pri = priority;
    }
    eta->et_unitmask |= mask;
    set_audio_mask(audio, mask);
    audio->ioa_Request.io_Error = 0;
}

static int select_audio_channels(const struct IOAudio *audio, ETASK *eta)
{
    ULONG count = (audio->ioa_Length < 16) ? audio->ioa_Length : 16;
    UBYTE available = AUDIO_CHANNELS & ~eta->et_unitmask;
    UBYTE eligible = available, chosen = 0;
    BYTE priority = audio->ioa_Request.io_Message.mn_Node.ln_Pri, best = priority;

    for (unsigned i = 0; i < count; i++)
    {
        UBYTE mask = audio->ioa_Data[i];

        if ((mask & available) == mask)
            return mask;
    }
    for (unsigned ch = 0; ch < 4; ch++)
        if (eta->et_units[ch].eu_pri < priority)
            eligible |= 1 << ch;
    for (unsigned i = 0; i < count; i++)
    {
        UBYTE mask = audio->ioa_Data[i];
        BYTE highest = ADALLOC_MINPREC;

        if ((mask & eligible) != mask)
            continue;
        for (unsigned ch = 0; ch < 4; ch++)
            if ((mask & eta->et_unitmask & (1 << ch)) &&
                eta->et_units[ch].eu_pri > highest)
                highest = eta->et_units[ch].eu_pri;
        if (highest < best)
        {
            chosen = mask;
            best = highest;
        }
    }

    return (chosen) ? chosen : -1;
}

static BOOL AllocateProc(struct IOAudio *audio, ETASK *eta)
{
    struct IORequest *io = &audio->ioa_Request;
    int chosen;
    UBYTE blocked;

    if (!audio->ioa_Length)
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
    chosen = select_audio_channels(audio, eta);
    blocked = (chosen > 0) ? chosen & locked_channels(eta) : 0;
    if (chosen >= 0 && !blocked)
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

static UBYTE command_channels(struct IOAudio *audio, ETASK *eta)
{
    UBYTE owned = owned_channels(audio, eta);

    audio->ioa_Request.io_Error = (owned && owned == audio_mask(audio))
        ? 0 : ADIOERR_NOALLOCATION;
    set_audio_mask(audio, owned);
    return owned;
}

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

static ULONG audio_step(const EUNIT *unit, UWORD period)
{
    return unit->eu_clock / ((period < AUDIO_MIN_PERIOD) ? AUDIO_MIN_PERIOD : period);
}

static void set_audio_pervol(EUNIT *unit, UWORD period, UWORD volume, BOOL sample_start)
{
    ULONG step = audio_step(unit, period);

    if (sample_start && step != unit->eu_step)
        unit->eu_fraction = 0;
    unit->eu_step = step;
    unit->eu_volume = (volume > 64) ? 64 : volume;
}

static BOOL channel_running(const EUNIT *unit)
{
    return unit->eu_usingme && !(unit->eu_status & UNIT_STOP);
}

static BOOL mixer_running(const ETASK *eta)
{
    for (unsigned ch = 0; ch < 4; ch++)
        if (channel_running(&eta->et_units[ch]))
            return TRUE;
    return FALSE;
}

static void start_audio_write(EUNIT *unit, BOOL contiguous)
{
    struct IOAudio *audio;

    if (unit->eu_usingme || (unit->eu_status & UNIT_STOP))
        return;
    audio = (struct IOAudio *)RemHead(&unit->eu_writewaitlist);
    if (!audio)
        return;

    unit->eu_usingme = audio;
    unit->eu_join = FALSE;
    unit->eu_index = 0;
    if (!contiguous)
        unit->eu_fraction = 0;
    unit->eu_data = audio->ioa_Data;
    unit->eu_datalen = audio->ioa_Length;
    if (unit->eu_datalen > AUDIO_MAX_LENGTH)
        unit->eu_datalen = AUDIO_MAX_LENGTH;
    unit->eu_len = (unit->eu_datalen < 2) ? 2 : unit->eu_datalen;
    unit->eu_cycles = audio->ioa_Cycles;
    set_audio_mask(audio, 1 << unit->eu_id);
    if (audio->ioa_Request.io_Flags & ADIOF_PERVOL)
        set_audio_pervol(unit, audio->ioa_Period, audio->ioa_Volume, contiguous);
    if (audio->ioa_Request.io_Flags & ADIOF_WRITEMESSAGE)
        ReplyMsg(&audio->ioa_WriteMsg);
}

static void audio_cycle_done(const ETASK *eta, EUNIT *unit, UQUAD end)
{
    BOOL last = unit->eu_cycles && --unit->eu_cycles == 0;
    UBYTE flags = unit->eu_cycleflags;

    unit->eu_end = end;
    unit->eu_index = 0;
    unit->eu_cycleflags &= ~CYCLE_PERVOL;
    if (flags & CYCLE_PERVOL)
        set_audio_pervol(unit, unit->eu_nextperiod, unit->eu_nextvolume, TRUE);

    if (last || (flags & CYCLE_FINISH))
    {
        unit->eu_join = last;
        D(bug("audio reply ch=%u end=%llu now=%llu error=%d\n", (unsigned)unit->eu_id,
              (unsigned long long)end, (unsigned long long)audio_now(eta),
              (last) ? 0 : IOERR_ABORTED));
        finish_audio_write(unit, (last) ? 0 : IOERR_ABORTED);
    }
    reply_cycle_waiters(unit, 0);
    start_audio_write(unit, TRUE);
    (void)eta; /* Uptime is needed only in the debug trace. */
}

static UQUAD cycle_distance(const EUNIT *unit)
{
    return (UQUAD)(unit->eu_len - unit->eu_index) * AUDIO_MIX_RATE - unit->eu_fraction;
}

static UQUAD frames_for_distance(UQUAD distance, ULONG step)
{
    return (distance + step - 1) / step;
}

static void render_audio_channel(EUNIT *unit, UQUAD start, ULONG frames)
{
    ULONG index = start % AUDIO_RING_FRAMES;
    BOOL playing = channel_running(unit);

    while (frames--)
    {
        LONG sample = 0;

        if (playing)
        {
            if (unit->eu_data && unit->eu_index < unit->eu_datalen)
                sample = (BYTE)unit->eu_data[unit->eu_index];
            sample *= 4 * unit->eu_volume;
            unit->eu_fraction += unit->eu_step;
            if (unit->eu_fraction >= AUDIO_MIX_RATE)
            {
                unit->eu_fraction -= AUDIO_MIX_RATE;
                unit->eu_index++;
            }
        }
        unit->eu_mix[index++] = sample;
        if (index == AUDIO_RING_FRAMES)
            index = 0;
    }
}

static void fail_audio_list(struct List *list, BYTE error)
{
    struct IOAudio *audio;

    while ((audio = (struct IOAudio *)RemHead(list)))
        reply_audio_error(audio, error);
}

static void fail_mix_stream(ETASK *eta, BYTE error)
{
    eta->et_fault_pending = FALSE;
    if (eta->et_fault)
        return;

    eta->et_fault = error;
    eta->et_stream = FALSE;
    D(bug("audio fault frame=%llu now=%llu error=%d\n", (unsigned long long)eta->et_frame,
          (unsigned long long)audio_now(eta), error));
    for (unsigned ch = 0; ch < 4; ch++)
        flush_audio_channel(eta, &eta->et_units[ch], error);
    fail_audio_list(&eta->et_locklist, error);
    fail_audio_list(&eta->et_allocatelist, error);
    eta->et_allocated = 0;
}

static void begin_mix_stream(ETASK *eta)
{
    if (eta->et_stream)
        return;

    eta->et_stream = TRUE;
    eta->et_prime = TRUE;
    eta->et_pack = eta->et_tail = eta->et_frame;
}

static void clear_mix_gap(ETASK *eta, UQUAD start, UQUAD end)
{
    if (start >= end)
        return;

    ULONG index = start % AUDIO_RING_FRAMES;
    ULONG count = end - start;
    ULONG first = AUDIO_RING_FRAMES - index;

    if (first > count)
        first = count;
    for (unsigned ch = 0; ch < 4; ch++)
    {
        WORD *mix = eta->et_units[ch].eu_mix;

        memset(&mix[index], 0, first * sizeof(*mix));
        memset(mix, 0, (count - first) * sizeof(*mix));
    }
}

/* The ring holds [pack, tail). Any silence between tail and frame is implicit. */
static void skip_mix_silence(ETASK *eta)
{
    if (eta->et_tail <= eta->et_pack)
        eta->et_pack = eta->et_tail = eta->et_frame;
}

static void make_mix_room(ETASK *eta)
{
    fill_mix_slots(eta, FALSE);
    UQUAD limit = eta->et_pack + AUDIO_RING_FRAMES;

    if (eta->et_frame >= limit)
    {
        /* Keep the newest PCM, dropping only enough whole blocks to make room. */
        UQUAD skip = 1 + (eta->et_frame - limit) / AUDIO_MIX_FRAMES;

        eta->et_pack += skip * AUDIO_MIX_FRAMES;
        skip_mix_silence(eta);
        D(bug("audio drop blocks=%llu pack=%llu now=%llu\n", (unsigned long long)skip,
              (unsigned long long)eta->et_pack, (unsigned long long)audio_now(eta)));
    }
}

static void render_silence(ETASK *eta, UQUAD end)
{
    eta->et_frame = end;
    skip_mix_silence(eta);
    if (!eta->et_pending && eta->et_tail == eta->et_pack)
        eta->et_stream = FALSE;
}

/* Render all channels to the next boundary before replying on any channel. */
static void render_mix_span(ETASK *eta, UQUAD end)
{
    begin_mix_stream(eta);
    if (eta->et_frame >= eta->et_pack + AUDIO_RING_FRAMES)
        make_mix_room(eta);
    UQUAD count = end - eta->et_frame;
    UQUAD room = eta->et_pack + AUDIO_RING_FRAMES;

    if (count > room - eta->et_frame)
        count = room - eta->et_frame;
    clear_mix_gap(eta, eta->et_tail, eta->et_frame);
    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = &eta->et_units[ch];

        if (channel_running(unit))
        {
            UQUAD cycle = frames_for_distance(cycle_distance(unit), unit->eu_step);

            if (cycle < count)
                count = cycle;
        }
    }
    for (unsigned ch = 0; ch < 4; ch++)
        render_audio_channel(&eta->et_units[ch], eta->et_frame, count);
    eta->et_tail = eta->et_frame += count;
    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = &eta->et_units[ch];

        if (channel_running(unit) && unit->eu_index == unit->eu_len)
            audio_cycle_done(eta, unit, eta->et_frame);
    }
}

static void render_until(ETASK *eta, UQUAD end)
{
    while (eta->et_frame < end && mixer_running(eta))
        render_mix_span(eta, end);
    if (eta->et_frame < end)
        render_silence(eta, end);
}

/* Only this channel's private, previously silent range is eligible for a join. */
static UQUAD render_join(const ETASK *eta, EUNIT *unit, UQUAD start, UQUAD end)
{
    while (start < end && channel_running(unit))
    {
        UQUAD cycle = frames_for_distance(cycle_distance(unit), unit->eu_step);
        ULONG count = (cycle < end - start) ? cycle : end - start;

        render_audio_channel(unit, start, count);
        start += count;
        if (unit->eu_index == unit->eu_len)
            audio_cycle_done(eta, unit, start);
    }
    return start;
}

static BOOL _CMD_WRITE(struct AudioControl *control, ETASK *eta)
{
    struct IOAudio *audio = control->target;
    UBYTE mask = audio_mask(audio);
    EUNIT *unit = &eta->et_units[writechn[mask]];
    struct MsgPort *port = audio->ioa_Request.io_Message.mn_ReplyPort;
    BOOL join;

    if (!(mask & (1 << unit->eu_id)) || !unit->eu_allockey ||
        unit->eu_allockey != audio->ioa_AllocKey)
    {
        set_audio_mask(audio, 0);
        audio->ioa_Request.io_Error = ADIOERR_NOALLOCATION;
        return TRUE;
    }
    join = unit->eu_join && !(unit->eu_status & UNIT_STOP) && unit->eu_end >= eta->et_pack &&
           eta->et_frame - unit->eu_end < AUDIO_JOIN_FRAMES;
    audio->ioa_Request.io_Flags &= ~IOF_QUICK;
    AddTail(&unit->eu_writewaitlist, &audio->ioa_Request.io_Message.mn_Node);
    if ((unit->eu_usingme || (unit->eu_status & UNIT_STOP)) &&
        port && (port->mp_Flags & PF_ACTION) == PA_CALL)
    {
        /* A later control in this snapshot can flush this still-unacknowledged write. */
        AddTail(&eta->et_writeacks, &control->message.mn_Node);
        control->deferred = TRUE;
    }

    /* A delayed refill still cannot overwrite another channel's samples. */
    if (join)
    {
        /* A join near the ring limit only needs room beyond its unsealed start. */
        if (eta->et_frame > eta->et_pack + AUDIO_RING_FRAMES)
            make_mix_room(eta);
        clear_mix_gap(eta, eta->et_tail, eta->et_frame);
        start_audio_write(unit, TRUE);
        UQUAD rendered = render_join(eta, unit, unit->eu_end, eta->et_frame);

        if (eta->et_tail < rendered)
            eta->et_tail = rendered;
    }
    else
        start_audio_write(unit, FALSE);
    return FALSE;
}

static void _ADCMD_FREE(struct IOAudio *audio, ETASK *eta, UBYTE owned)
{
    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = &eta->et_units[ch];

        if (!(owned & (1 << ch)))
            continue;
        ResetUnit(eta, unit);
        unit->eu_allockey = 0;
        unit->eu_pri = ADALLOC_MINPREC;
    }
    eta->et_unitmask &= ~owned;
    release_audio_locks(eta, owned);
}

static BOOL lock_audio(struct IOAudio *audio, ETASK *eta, UBYTE owned)
{
    if (!owned || audio->ioa_Request.io_Error)
    {
        set_audio_mask(audio, 0);
        return TRUE;
    }
    audio->ioa_Request.io_Flags &= ~IOF_QUICK;
    AddTail(&eta->et_locklist, &audio->ioa_Request.io_Message.mn_Node);
    return FALSE;
}

static void audio_pervol(EUNIT *unit, const struct IOAudio *audio, BOOL sync, BOOL boundary)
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
        set_audio_pervol(unit, audio->ioa_Period, audio->ioa_Volume, boundary);
    }
}

static void audio_finish(EUNIT *unit, BOOL sync)
{
    if (sync)
        unit->eu_cycleflags |= CYCLE_FINISH;
    else if (unit->eu_usingme)
    {
        finish_audio_write(unit, IOERR_ABORTED);
        reply_cycle_waiters(unit, IOERR_ABORTED);
        start_audio_write(unit, FALSE);
    }
}

static void audio_channel_command(ETASK *eta, EUNIT *unit, const struct IOAudio *audio,
                                  UWORD command)
{
    BOOL sync = channel_running(unit) && (audio->ioa_Request.io_Flags & ADIOF_SYNCCYCLE);

    switch (command)
    {
    case CMD_START:
        unit->eu_status &= ~UNIT_STOP;
        start_audio_write(unit, FALSE);
        break;
    case CMD_STOP:
        unit->eu_status |= UNIT_STOP;
        break;
    case CMD_FLUSH:
        flush_audio_channel(eta, unit, IOERR_ABORTED);
        break;
    case CMD_RESET:
        ResetUnit(eta, unit);
        break;
    case ADCMD_PERVOL:
        audio_pervol(unit, audio, sync, unit->eu_end == eta->et_frame);
        break;
    case ADCMD_FINISH:
        audio_finish(unit, sync);
        break;
    case ADCMD_SETPREC:
        unit->eu_pri = audio->ioa_Request.io_Message.mn_Node.ln_Pri;
        break;
    }
}

static BOOL read_or_wait_audio(struct IOAudio *audio, ETASK *eta, UWORD command)
{
    UBYTE mask = audio_mask(audio);
    EUNIT *unit = &eta->et_units[writechn[mask]];
    BOOL playing;

    if (command == CMD_READ)
        audio->ioa_Data = NULL;
    if (!mask || !unit->eu_allockey || unit->eu_allockey != audio->ioa_AllocKey)
    {
        set_audio_mask(audio, 0);
        audio->ioa_Request.io_Error = ADIOERR_NOALLOCATION;
        return TRUE;
    }
    unit->eu_join = FALSE;
    playing = channel_running(unit);
    if (command == CMD_READ)
    {
        set_audio_mask(audio, 1 << unit->eu_id);
        if (playing)
            audio->ioa_Data = (UBYTE *)unit->eu_usingme;
    }
    else if (playing)
    {
        set_audio_mask(audio, 1 << unit->eu_id);
        audio->ioa_Request.io_Flags &= ~IOF_QUICK;
        AddTail(&unit->eu_waitcyclelist, &audio->ioa_Request.io_Message.mn_Node);
        return FALSE;
    }
    else
        set_audio_mask(audio, 0);
    return TRUE;
}

static BOOL unlink_audio_request(struct List *list, struct IOAudio *audio)
{
    struct Node *target = (struct Node *)audio;

    for (struct Node *node = list->lh_Head; node->ln_Succ; node = node->ln_Succ)
        if (node == target)
        {
            Remove(node);
            return TRUE;
        }
    return FALSE;
}

static BOOL abort_unit_write(struct IOAudio *audio, EUNIT *unit)
{
    if (unit->eu_usingme == audio)
    {
        unit->eu_join = FALSE;
        finish_audio_write(unit, IOERR_ABORTED);
        reply_cycle_waiters(unit, IOERR_ABORTED);
        start_audio_write(unit, FALSE);
        return TRUE;
    }
    if (unlink_audio_request(&unit->eu_writewaitlist, audio) ||
        unlink_audio_request(&unit->eu_waitcyclelist, audio))
    {
        unit->eu_join = FALSE;
        reply_audio_error(audio, IOERR_ABORTED);
        return TRUE;
    }
    return FALSE;
}

static void abort_audio_request(struct IOAudio *audio, ETASK *eta)
{
    for (unsigned ch = 0; ch < 4; ch++)
        if (abort_unit_write(audio, &eta->et_units[ch]))
            return;
    if (unlink_audio_request(&eta->et_locklist, audio))
    {
        /* Abort the notification. FREE still owns allocation and lock teardown. */
        UBYTE mask = audio_mask(audio);

        eta->et_heldlocks |= mask;
        observe_audio_channels(eta, mask);
        reply_audio_error(audio, IOERR_ABORTED);
    }
    else if (unlink_audio_request(&eta->et_allocatelist, audio))
    {
        eta->et_allocated--;
        reply_audio_error(audio, IOERR_ABORTED);
    }
}

/* A synchronous callback on the worker can deadlock waiting for its own command.
 * Keep early WRITE callbacks in the submitter, like CLEAR and UPDATE replies.
 */
static void reply_audio_control(const ETASK *eta, struct AudioControl *control)
{
    struct IORequest *io = &control->target->ioa_Request;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;

    if (io->io_Flags & IOF_QUICK)
        return;

    trace_audio_reply(control->target);
    if ((eta->et_fault && !control->closing) ||
        control->command == CMD_CLEAR || control->command == CMD_UPDATE ||
        (control->command == CMD_WRITE && port && (port->mp_Flags & PF_ACTION) == PA_CALL))
        control->reply = TRUE;
    else
        ReplyMsg(&io->io_Message);
}

static void check_audio_buffer(struct IOAudio *audio, ETASK *eta)
{
    UBYTE mask = audio_mask(audio), matched = 0;

    for (unsigned ch = 0; ch < 4; ch++)
        if ((mask & (1 << ch)) && eta->et_units[ch].eu_allockey == audio->ioa_AllocKey)
            matched |= 1 << ch;
    observe_audio_channels(eta, matched);
    set_audio_mask(audio, matched);
    audio->ioa_Request.io_Error = (matched && matched == mask) ? 0 : ADIOERR_NOALLOCATION;
}

static BOOL process_audio_command(ETASK *eta, struct AudioControl *control, UBYTE *retry)
{
    UWORD command = control->command;
    struct IOAudio *audio = control->target;
    UBYTE owned;

    if (command == CMD_ABORTIO)
    {
        abort_audio_request(audio, eta);
        return FALSE;
    }
    if (eta->et_fault && !control->closing)
    {
        audio->ioa_Request.io_Error = eta->et_fault;
        if (command == CMD_READ)
            audio->ioa_Data = NULL;
        return TRUE;
    }
    if (command == CMD_WRITE)
        return _CMD_WRITE(control, eta);
    if (command == ADCMD_ALLOCATE)
        return AllocateProc(audio, eta);
    if (command == CMD_READ || command == ADCMD_WAITCYCLE)
        return read_or_wait_audio(audio, eta, command);
    if (command == CMD_CLEAR || command == CMD_UPDATE)
    {
        check_audio_buffer(audio, eta);
        return TRUE;
    }

    owned = command_channels(audio, eta);
    observe_audio_channels(eta, owned);
    if (command == ADCMD_LOCK)
        return lock_audio(audio, eta, owned);
    if (command == ADCMD_FREE)
        _ADCMD_FREE(audio, eta, owned);
    else
        for (unsigned ch = 0; ch < 4; ch++)
            if (owned & (1 << ch))
                audio_channel_command(eta, &eta->et_units[ch], audio, command);
    if (command == ADCMD_FREE || command == ADCMD_SETPREC)
        *retry = owned;
    return TRUE;
}

static void process_UnitsCmd(struct AudioControl *control, ETASK *eta)
{
    UBYTE retry = 0;

    D(if (control->command == CMD_WRITE || control->command == CMD_STOP)
        bug("audio queue cmd=%u stamp=%llu frame=%llu service=%llu\n",
            (unsigned)control->command, (unsigned long long)control->stamp,
            (unsigned long long)control->frame, (unsigned long long)audio_now(eta)));
    if (process_audio_command(eta, control, &retry))
        reply_audio_control(eta, control);
    if (retry)
        ReAllocateUnits(eta);
    if (!control->deferred)
        SignalAudioAck(&control->ack);
}

static UQUAD channel_deadline(const EUNIT *unit)
{
    UQUAD distance, next;
    ULONG step;

    if (!channel_running(unit))
        return 0;
    distance = cycle_distance(unit);
    step = unit->eu_step;
    next = frames_for_distance(distance, step);
    if ((unit->eu_cycleflags & CYCLE_FINISH) || !IsListEmpty(&unit->eu_waitcyclelist))
        return next;

    if (!unit->eu_cycles)
        return 0;
    distance += (UQUAD)(unit->eu_cycles - 1) * unit->eu_len * AUDIO_MIX_RATE;
    if (unit->eu_cycles > 1 && (unit->eu_cycleflags & CYCLE_PERVOL))
    {
        ULONG new_step = audio_step(unit, unit->eu_nextperiod);

        if (new_step != step)
            return next + frames_for_distance(
                (UQUAD)(unit->eu_cycles - 1) * unit->eu_len * AUDIO_MIX_RATE, new_step);
    }
    return frames_for_distance(distance, step);
}

static void cancel_audio_timer(ETASK *eta)
{
    if (eta->et_alarm)
    {
        struct IORequest *io = &eta->et_timer->tr_node;

        if (!CheckIO(io))
            AbortIO(io);
        WaitIO(io);
        io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        eta->et_alarm = 0;
    }
}

static void reap_audio_timer(ETASK *eta)
{
    struct Message *message = GetMsg(eta->et_porttimer);

    if (message)
    {
        message->mn_Node.ln_Type = NT_FREEMSG;
        eta->et_alarm = 0;
    }
}

static void arm_audio_timer(ETASK *eta, UQUAD deadline)
{
    struct timerequest *timer = eta->et_timer;
    UQUAD now, delay;

    if (deadline == eta->et_alarm)
        return;
    cancel_audio_timer(eta);
    if (!deadline)
        return;
    now = audio_now(eta);
    delay = (deadline > now) ? deadline - now : 1;
    timer->tr_time.tv_secs = delay / AUDIO_US_PER_SEC;
    timer->tr_time.tv_micro = delay % AUDIO_US_PER_SEC;
    timer->tr_node.io_Command = TR_ADDREQUEST;
    timer->tr_node.io_Error = 0;
    timer->tr_node.io_Flags = 0;
    eta->et_alarm = deadline;
    D(bug("audio deadline time=%llu delay=%llu frame=%llu\n", (unsigned long long)deadline,
          (unsigned long long)delay, (unsigned long long)eta->et_frame));
    BeginIO(&timer->tr_node);
}

static UQUAD frame_deadline(ETASK *eta, UQUAD frame)
{
    UQUAD now, current, delay = 0;

    ObtainSemaphore(&emasys0.es_submitsem);
    now = audio_now(eta);
    current = stamp_audio_clock(eta, now);
    if (frame > current)
    {
        UQUAD frames = frame - current;
        ULONG rate = eta->et_clock_rate;
        UQUAD fraction = (frames % rate) * AUDIO_CLOCK_SCALE;

        delay = (frames / rate) * AUDIO_CLOCK_SCALE;
        if (fraction >= eta->et_clock_frac)
            delay += frames_for_distance(fraction - eta->et_clock_frac, rate);
        else
            delay -= (eta->et_clock_frac - fraction) / rate;
    }
    ReleaseSemaphore(&emasys0.es_submitsem);
    return now + delay;
}

static UQUAD next_audio_deadline(ETASK *eta)
{
    UQUAD first = 0;

    if (eta->et_fault)
        return 0;
    for (unsigned ch = 0; ch < 4; ch++)
    {
        UQUAD span = channel_deadline(&eta->et_units[ch]);

        if (span && (!first || eta->et_frame + span < first))
            first = eta->et_frame + span;
    }
    if (eta->et_stream && (eta->et_tail > eta->et_pack || mixer_running(eta)))
    {
        UQUAD end = eta->et_pack + AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES;

        if (eta->et_pending == 3)
        {
            /* Wake to advance playback when the ring first needs room. */
            if (!mixer_running(eta))
                return (first) ? frame_deadline(eta, first) : 0;
            end = eta->et_pack + AUDIO_RING_FRAMES + 1;
            if (end <= eta->et_frame)
                end = eta->et_frame + 1;
        }
        if (!first || end < first)
            first = end;
    }
    return (first) ? frame_deadline(eta, first) : 0;
}

static WORD mix_saturate(LONG value)
{
    if (value > 32767)
        return 32767;
    if (value < -32768)
        return -32768;
    return value;
}

static void pack_mix_frames(ETASK *eta, WORD output[][2])
{
    D(bug("audio pack start=%llu now=%llu\n",
          (unsigned long long)eta->et_pack, (unsigned long long)audio_now(eta)));
    for (ULONG i = 0; i < AUDIO_MIX_FRAMES; i++)
    {
        UQUAD frame = eta->et_pack + i;
        ULONG pos = frame % AUDIO_RING_FRAMES;

        if (frame < eta->et_tail)
        {
            output[i][0] = mix_saturate(eta->et_units[0].eu_mix[pos] +
                                        eta->et_units[3].eu_mix[pos]);
            output[i][1] = mix_saturate(eta->et_units[1].eu_mix[pos] +
                                        eta->et_units[2].eu_mix[pos]);
        }
        else
            output[i][0] = output[i][1] = 0;
    }
}

static void submit_mix_slot(ETASK *eta, UBYTE slot, ULONG frames, UQUAD end)
{
    struct AHIRequest *ahi = &eta->et_ahi[slot];

    *ahi = *eta->et_openahireq;
    ahi->ahir_Std.io_Message.mn_Node.ln_Pri = 0;
    ahi->ahir_Std.io_Command = CMD_WRITE;
    ahi->ahir_Std.io_Flags = 0;
    ahi->ahir_Std.io_Error = 0;
    ahi->ahir_Std.io_Data = eta->et_output[slot];
    ahi->ahir_Std.io_Length = frames * sizeof(eta->et_output[slot][0]);
    ahi->ahir_Std.io_Actual = 0;
    ahi->ahir_Std.io_Offset = 0;
    ahi->ahir_Type = AHIST_S16S;
    ahi->ahir_Frequency = AUDIO_MIX_RATE;
    ahi->ahir_Volume = 0x10000;
    ahi->ahir_Position = 0x8000;
    ahi->ahir_Link = (eta->et_pending) ? &eta->et_ahi[eta->et_last] : NULL;
    eta->et_last = slot;
    eta->et_pending |= 1 << slot;
    eta->et_slot_end[slot] = end;
    D(bug("audio submit slot=%u frames=%lu end=%llu linked=%p now=%llu\n",
          (unsigned)slot, (unsigned long)frames, (unsigned long long)end,
          (void *)ahi->ahir_Link, (unsigned long long)audio_now(eta)));
    BeginIO((struct IORequest *)ahi);
}

static void fill_mix_slots(ETASK *eta, BOOL closing)
{
    if (eta->et_fault || eta->et_fault_pending)
        return;
    if (!eta->et_pending && eta->et_tail <= eta->et_pack && !mixer_running(eta))
        eta->et_stream = FALSE;
    if (!closing && mixer_running(eta))
        begin_mix_stream(eta);

    while (eta->et_stream && eta->et_pending != 3)
    {
        UBYTE slot = (eta->et_pending & 1) ? 1 : 0;
        UQUAD end = eta->et_pack + AUDIO_MIX_FRAMES;

        if (eta->et_prime && (eta->et_tail > eta->et_pack || mixer_running(eta)))
        {
            memset(eta->et_output[slot], 0, sizeof(eta->et_output[slot]));
            eta->et_prime = FALSE;
            submit_mix_slot(eta, slot, AUDIO_PRIMER_FRAMES, 0);
            continue;
        }
        if (eta->et_tail <= eta->et_pack && !mixer_running(eta))
            break;
        if (!closing && eta->et_frame < end + AUDIO_JOIN_FRAMES)
            break;

        pack_mix_frames(eta, eta->et_output[slot]);
        eta->et_pack = end;
        if (!closing)
            skip_mix_silence(eta);
        submit_mix_slot(eta, slot, AUDIO_MIX_FRAMES, end);
    }
}

/* Average a run of linked replies, excluding startup, batches and underruns. */
static void track_mix_rate(ETASK *eta, UQUAD now, UQUAD end)
{
    if (!end || !eta->et_pending || end != eta->et_rate_last + AUDIO_MIX_FRAMES)
    {
        eta->et_rate_frame = end;
        eta->et_rate_time = now;
    }
    else if (now > eta->et_rate_time &&
             end - eta->et_rate_frame >= AUDIO_CLOCK_CHUNKS * AUDIO_MIX_FRAMES)
    {
        UQUAD rate = (end - eta->et_rate_frame) * AUDIO_CLOCK_SCALE / (now - eta->et_rate_time);
        const ULONG limit = AUDIO_RATE_MILLIHZ / 50;

        if (rate > AUDIO_RATE_MILLIHZ + limit)
            rate = AUDIO_RATE_MILLIHZ + limit;
        if (rate < AUDIO_RATE_MILLIHZ - limit)
            rate = AUDIO_RATE_MILLIHZ - limit;
        ObtainSemaphore(&emasys0.es_submitsem);
        stamp_audio_clock(eta, audio_now(eta));
        eta->et_clock_rate = (eta->et_clock_rate + rate) / 2;
        ReleaseSemaphore(&emasys0.es_submitsem);
        eta->et_rate_frame = end;
        eta->et_rate_time = now;
    }
    eta->et_rate_last = end;
}

static BYTE collect_mix_replies(ETASK *eta, UQUAD *fault_frame)
{
    struct Message *message;
    UQUAD end = 0;
    unsigned completed = 0;
    BYTE error = 0;

    while ((message = GetMsg(eta->et_portahi)))
    {
        struct AHIRequest *ahi = (struct AHIRequest *)message;
        UBYTE slot = (ahi == &eta->et_ahi[0]) ? 0 : 1;
        BYTE result = ahi->ahir_Std.io_Error;

        if (!error && result)
        {
            error = result;
            if (fault_frame)
                *fault_frame = stamp_audio_clock(eta, audio_now(eta));
        }
        eta->et_pending &= ~(1 << slot);
        end = eta->et_slot_end[slot];
        D(bug("audio slot release slot=%u end=%llu now=%llu error=%d\n",
              (unsigned)slot, (unsigned long long)end, (unsigned long long)audio_now(eta),
              result));
        message->mn_Node.ln_Type = NT_FREEMSG;
        completed++;
    }
    if (completed && !error && !eta->et_fault)
        track_mix_rate(eta, audio_now(eta), (completed == 1) ? end : 0);
    if (eta->et_pending == 1 || eta->et_pending == 2)
        eta->et_last = (eta->et_pending == 1) ? 0 : 1;
    return error;
}

static ULONG audio_port_signal(const struct MsgPort *port)
{
    return 1UL << port->mp_SigBit;
}

static LONG cancel_mix_slot(ETASK *eta, struct IORequest *io)
{
    ULONG signals = audio_port_signal(eta->et_portahi) | audio_port_signal(eta->et_porttimer);

    while (!CheckIO(io))
    {
        AbortIO(io);
        if (CheckIO(io))
            break;
        /* AHI may have dequeued the write without linking or holding it yet. */
        arm_audio_timer(eta, audio_now(eta) + AUDIO_ABORT_RETRY_US);
        Wait(signals);
        reap_audio_timer(eta);
    }
    cancel_audio_timer(eta);
    return WaitIO(io);
}

static void abort_mix_slots(ETASK *eta)
{
    for (unsigned n = 0; n < 2; n++)
    {
        UBYTE slot = eta->et_last ^ 1 ^ n;
        struct IORequest *io = (struct IORequest *)&eta->et_ahi[slot];
        LONG error;

        if (!(eta->et_pending & (1 << slot)))
            continue;
        error = cancel_mix_slot(eta, io);
        if (error && error != IOERR_ABORTED)
            fail_mix_stream(eta, error);
        io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        eta->et_pending &= ~(1 << slot);
    }
}

static void drain_mix_stream(ETASK *eta)
{
    ULONG signals = audio_port_signal(eta->et_portahi) | audio_port_signal(eta->et_porttimer);
    UQUAD deadline = audio_now(eta) + AUDIO_CLOSE_US;

    arm_audio_timer(eta, deadline);
    for (;;)
    {
        BYTE error = collect_mix_replies(eta, NULL);

        if (error)
            fail_mix_stream(eta, error);
        reap_audio_timer(eta);
        if (eta->et_fault || audio_now(eta) >= deadline)
            break;
        fill_mix_slots(eta, TRUE);
        if (!eta->et_pending)
            break;
        /* Re-arm if timer.device rounded its reply down. */
        arm_audio_timer(eta, deadline);
        Wait(signals);
    }
    cancel_audio_timer(eta);
    abort_mix_slots(eta);
}

static void free_ETask(ETASK *eta)
{
    if (eta->et_timerbase)
        CloseDevice(&eta->et_timer->tr_node);
    if (eta->et_timer)
        DeleteIORequest(eta->et_timer);
    if (eta->et_openahireq)
    {
        CloseDevice((struct IORequest *)eta->et_openahireq);
        DeleteIORequest(eta->et_openahireq);
    }
    if (eta->et_gfxbase)
        CloseLibrary((struct Library *)eta->et_gfxbase);
    if (eta->et_porttimer)
        DeleteMsgPort(eta->et_porttimer);
    if (eta->et_portahi)
        DeleteMsgPort(eta->et_portahi);
    if (eta->et_portunits)
        DeleteMsgPort(eta->et_portunits);
    FreeMem(eta, sizeof(*eta));
}

static BOOL open_mix_devices(ETASK *eta)
{
    struct AHIRequest *ahi = CreateIORequest(eta->et_portahi, sizeof(*ahi));

    if (!ahi)
        return FALSE;
    ahi->ahir_Version = 4;
    if (OpenDevice((CONST_STRPTR)"ahi.device", AHI_DEFAULT_UNIT, (struct IORequest *)ahi, 0))
    {
        DeleteIORequest(ahi);
        return FALSE;
    }
    eta->et_openahireq = ahi;
    eta->et_timer = CreateIORequest(eta->et_porttimer, sizeof(*eta->et_timer));
    if (!eta->et_timer)
        return FALSE;
    if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, &eta->et_timer->tr_node, 0))
        return FALSE;
    eta->et_timerbase = eta->et_timer->tr_node.io_Device;
    return TRUE;
}

static BOOL init_mix_worker(ETASK *eta)
{
    ULONG clock;

    eta->et_portunits = CreateMsgPort();
    eta->et_portahi = CreateMsgPort();
    eta->et_porttimer = CreateMsgPort();
    if (!eta->et_portunits || !eta->et_portahi || !eta->et_porttimer || !open_mix_devices(eta))
        return FALSE;
    eta->et_gfxbase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 0);
    if (!eta->et_gfxbase)
        return FALSE;

    clock = (eta->et_gfxbase->DisplayFlags & PAL) ? AUDIO_PAL_CLOCK : AUDIO_NTSC_CLOCK;
    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = &eta->et_units[ch];

        NewList(&unit->eu_writewaitlist);
        NewList(&unit->eu_waitcyclelist);
        unit->eu_clock = clock;
        unit->eu_step = audio_step(unit, 65535);
        unit->eu_id = ch;
        unit->eu_pri = ADALLOC_MINPREC;
    }
    eta->et_clock_rate = AUDIO_RATE_MILLIHZ;
    eta->et_clock_time = audio_now(eta);
    return TRUE;
}

static ETASK *init_ETask(void)
{
    ETASK *eta = AllocMem(sizeof(*eta), MEM_TYPE);

    if (!eta)
        return NULL;
    eta->et_key = 1;
    NewList(&eta->et_locklist);
    NewList(&eta->et_allocatelist);
    NewList(&eta->et_writeacks);
    if (init_mix_worker(eta))
        return eta;

    free_ETask(eta);
    return NULL;
}

static void acknowledge_audio_writes(ETASK *eta)
{
    struct AudioControl *control;

    while ((control = (struct AudioControl *)RemHead(&eta->et_writeacks)))
        SignalAudioAck(&control->ack);
}

static void _CMD_CLOSE(ETASK *eta, BYTE error)
{
    for (unsigned ch = 0; ch < 4; ch++)
        flush_audio_channel(eta, &eta->et_units[ch], IOERR_ABORTED);
    fail_audio_list(&eta->et_locklist, IOERR_ABORTED);
    fail_audio_list(&eta->et_allocatelist, IOERR_ABORTED);
    acknowledge_audio_writes(eta);
    if (error)
        fail_mix_stream(eta, error);
    drain_mix_stream(eta);
    free_ETask(eta);
}

static BOOL service_audio_commands(ETASK *eta)
{
    struct List inbox;
    struct AudioControl *control;
    UQUAD now, horizon, fault_frame = 0;
    BYTE error;

    reap_audio_timer(eta);
    NewList(&inbox);
    now = snapshot_audio_inbox(eta, &inbox, &error, &fault_frame);
    horizon = (error) ? fault_frame : now;
    while ((control = (struct AudioControl *)RemHead(&inbox)))
    {
        render_until(eta, control->frame);
        if (control->command == CMD_CLOSE)
        {
            _CMD_CLOSE(eta, error);
            SignalAudioAck(&control->ack);
            return FALSE;
        }
        process_UnitsCmd(control, eta);
    }
    acknowledge_audio_writes(eta);
    render_until(eta, horizon);
    if (error)
    {
        fail_mix_stream(eta, error);
        if (eta->et_frame < now)
            render_silence(eta, now);
    }
    fill_mix_slots(eta, FALSE);
    arm_audio_timer(eta, next_audio_deadline(eta));
    return TRUE;
}

static void publish_audio_worker(ETASK *eta)
{
    /* Even a failed worker can exit before CreateNewProc returns to the opener. */
    __atomic_store_n(&ematsys0.ts_workeraddr, (IPTR)FindTask(NULL), __ATOMIC_RELEASE);
    global_eta = eta;
    SignalAudioAck(&ematsys0.ts_start);
}

LONG TaskBody(void)
{
    ETASK *eta = init_ETask();

    publish_audio_worker(eta);
    if (eta)
    {
        ULONG signals = audio_port_signal(eta->et_portunits) | audio_port_signal(eta->et_portahi) |
                        audio_port_signal(eta->et_porttimer);

        do
        {
            Wait(signals);
            D(bug("audio wake now=%llu\n", (unsigned long long)audio_now(eta)));
        } while (service_audio_commands(eta));
    }
    return 0;
}

static void audio_control(UWORD command, struct IOAudio *target)
{
    if (!send_audio_control(command, target, FALSE))
    {
        target->ioa_Request.io_Error = IOERR_ABORTED;
        D(if (!(target->ioa_Request.io_Flags & IOF_QUICK))
            bug("audio reply cmd=%u req=%p admission closed error=%d\n",
                (unsigned)command, (void *)target, IOERR_ABORTED));
        reply_audio_command(target);
    }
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

void audio_WAITCYCLE(struct IOAudio *audioio)
{
    audio_control(ADCMD_WAITCYCLE, audioio);
}

void audio_START(struct IOAudio *audioio)
{
    audio_control(CMD_START, audioio);
}

void audio_STOP(struct IOAudio *audioio)
{
    audio_control(CMD_STOP, audioio);
}

void audio_READ(struct IOAudio *audioio)
{
    audio_control(CMD_READ, audioio);
}

void audio_RESET(struct IOAudio *audioio)
{
    audio_control(CMD_RESET, audioio);
}

void audio_FREE(struct IOAudio *audioio)
{
    audio_control(ADCMD_FREE, audioio);
}

void audio_FLUSH(struct IOAudio *audioio)
{
    audio_control(CMD_FLUSH, audioio);
}

void audio_ALLOCATE(struct IOAudio *audioio)
{
    audio_control(ADCMD_ALLOCATE, audioio);
}

void audio_WRITE(struct IOAudio *audioio)
{
    audio_control(CMD_WRITE, audioio);
}

void audio_CLEAR(struct IOAudio *audioio)
{
    audio_control(CMD_CLEAR, audioio);
}

void audio_UPDATE(struct IOAudio *audioio)
{
    audio_control(CMD_UPDATE, audioio);
}

void audio_SETPREC(struct IOAudio *audioio)
{
    audio_control(ADCMD_SETPREC, audioio);
}

LONG audio_ABORTIO(struct IOAudio *audioio)
{
    return (send_audio_control(CMD_ABORTIO, audioio, FALSE)) ? 0 : IOERR_ABORTED;
}

void audio_CloseChannels(struct IOAudio *audioio)
{
    send_audio_control(ADCMD_FREE, audioio, TRUE);
}

void audio_CLOSE(void)
{
    send_audio_control(CMD_CLOSE, NULL, TRUE);
}
