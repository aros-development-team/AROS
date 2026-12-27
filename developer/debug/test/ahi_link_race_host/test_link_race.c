/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ahi_device.h>
#include <exec/errors.h>

static struct AHIDevUnit unit;
static struct AHIBase base;
static struct AHIPrivAudioCtrl audioctrl;
static struct Library dummy_sublib;
static struct Voice voices[4];
static struct MsgPort reply_port;
static struct Task master;
static unsigned int replies;
static BOOL unit_locked;
static BOOL interrupts_disabled;
static BOOL ahi_disabled;
static BOOL port_locked;
static const char *test_name;
static int failures;

/* Optional sound-hook race injected just as NewWriter enters AHIsub_Disable(). */
static struct AHIRequest *preempt_req;
static int preempt_channel;
static ULONG preempt_next_offset;

static int set_sound_calls;
static int last_set_sound_channel;
static ULONG last_set_sound_id;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s: FAILED %s\n", test_name, #condition); \
        ++failures; \
    } \
} while (0)

static void init_list(struct MinList *list)
{
    list->mlh_Head = (struct MinNode *)&list->mlh_Tail;
    list->mlh_Tail = NULL;
    list->mlh_TailPred = (struct MinNode *)&list->mlh_Head;
}

static void append_node(struct MinList *list, struct Node *node)
{
    struct MinNode *entry = (struct MinNode *)node;

    entry->mln_Succ = (struct MinNode *)&list->mlh_Tail;
    entry->mln_Pred = list->mlh_TailPred;
    list->mlh_TailPred->mln_Succ = entry;
    list->mlh_TailPred = entry;
}

static BOOL contains(const struct MinList *list, const struct Node *target)
{
    const struct MinNode *node;

    for (node = list->mlh_Head; node->mln_Succ != NULL; node = node->mln_Succ) {
        if (node == (const struct MinNode *)target)
            return TRUE;
    }
    return FALSE;
}

static struct Node *FindNode(struct List *list, struct Node *node)
{
    assert(unit_locked);
    if (list == &unit.Unit.unit_MsgPort.mp_MsgList) {
        assert(interrupts_disabled);
#ifdef __AROSEXEC_SMP__
        assert(port_locked);
#endif
    }
    return contains((struct MinList *)list, node) ? node : NULL;
}

static void Remove(struct Node *node)
{
    assert(unit_locked);
    if (contains((struct MinList *)&unit.Unit.unit_MsgPort.mp_MsgList, node)) {
        assert(interrupts_disabled);
#ifdef __AROSEXEC_SMP__
        assert(port_locked);
#endif
    }
    node->ln_Pred->ln_Succ = node->ln_Succ;
    node->ln_Succ->ln_Pred = node->ln_Pred;
}

static void NewList(struct List *list)
{
    init_list((struct MinList *)list);
}

static void AddTail(struct List *list, struct Node *node)
{
    append_node((struct MinList *)list, node);
}

static void Enqueue(const struct List *list, struct Node *node)
{
    struct Node *cur;

    assert(unit_locked);
    for (cur = list->lh_Head; cur->ln_Succ != NULL; cur = cur->ln_Succ) {
        if (node->ln_Pri > cur->ln_Pri)
            break;
    }
    node->ln_Succ = cur;
    node->ln_Pred = cur->ln_Pred;
    cur->ln_Pred->ln_Succ = node;
    cur->ln_Pred = node;
}

static struct Node *RemHead(struct List *list)
{
    struct MinList *ml = (struct MinList *)list;
    struct Node *node = (struct Node *)ml->mlh_Head;

    if (node->ln_Succ == NULL)
        return NULL;
    Remove(node);
    return node;
}

static struct Node *RemTail(struct List *list)
{
    struct MinList *ml = (struct MinList *)list;
    struct Node *node = (struct Node *)ml->mlh_TailPred;

    if (node->ln_Pred == NULL)
        return NULL;
    Remove(node);
    return node;
}

static void ReplyMsg(struct Message *message)
{
    struct Node *node = &message->mn_Node;

    assert(unit_locked && !interrupts_disabled && !port_locked);
    assert(node->ln_Type == NT_MESSAGE);
    assert(message->mn_ReplyPort == &reply_port);
    assert(!contains((struct MinList *)&unit.Unit.unit_MsgPort.mp_MsgList, node));
    assert(!contains(&unit.ReadList, node));
    assert(!contains(&unit.PlayingList, node));
    assert(!contains(&unit.SilentList, node));
    assert(!contains(&unit.WaitingList, node));
    assert(!contains(&unit.RequestQueue, node));
    node->ln_Type = NT_REPLYMSG;
    append_node((struct MinList *)&reply_port.mp_MsgList, node);
    ++replies;
}

static void AHIObtainSemaphore(const struct SignalSemaphore *lock)
{
    assert(lock == &unit.Lock && !unit_locked);
    unit_locked = TRUE;
}

static void AHIReleaseSemaphore(const struct SignalSemaphore *lock)
{
    assert(lock == &unit.Lock && unit_locked);
    assert(!interrupts_disabled && !port_locked && !ahi_disabled);
    unit_locked = FALSE;
}

static void Disable(void)
{
    assert(unit_locked && !interrupts_disabled);
    interrupts_disabled = TRUE;
}

static void Enable(void)
{
    assert(interrupts_disabled && !port_locked);
    interrupts_disabled = FALSE;
}

#ifdef __AROSEXEC_SMP__
static APTR OpenResource(const char *name)
{
    assert(strcmp(name, "execlock.resource") == 0);
    return &port_locked;
}

static void obtain_lock(APTR resource, const spinlock_t *lock, ULONG mode, ULONG flags)
{
    assert(resource == &port_locked && lock == &unit.Unit.unit_MsgPort.mp_SpinLock);
    assert(mode == SPINLOCK_MODE_WRITE && flags == 0);
    assert(interrupts_disabled && !port_locked);
    port_locked = TRUE;
}

static void release_lock(APTR resource, const spinlock_t *lock, ULONG flags)
{
    assert(resource == &port_locked && lock == &unit.Unit.unit_MsgPort.mp_SpinLock);
    assert(flags == 0 && interrupts_disabled && port_locked);
    port_locked = FALSE;
}

#define ObtainLock(lock, mode, flags) obtain_lock(ExecLockBase, lock, mode, flags)
#define ReleaseLock(lock, flags) release_lock(ExecLockBase, lock, flags)
#endif

static void AHIsub_Disable(const struct AHIAudioCtrlDrv *ctrl)
{
    assert(ctrl == &audioctrl.ac);
    assert(!ahi_disabled);
    if (preempt_req != NULL) {
        struct AHIRequest *r = preempt_req;
        preempt_req = NULL;
        r->ahir_Std.io_Command = AHICMD_WRITTEN;
        voices[preempt_channel].PlayingRequest = voices[preempt_channel].QueuedRequest;
        voices[preempt_channel].Flags |= VF_STARTED;
        voices[preempt_channel].QueuedRequest = NULL;
        voices[preempt_channel].NextOffset = preempt_next_offset;
    }
    ahi_disabled = TRUE;
}

static void AHIsub_Enable(const struct AHIAudioCtrlDrv *ctrl)
{
    assert(ctrl == &audioctrl.ac);
    assert(ahi_disabled);
    ahi_disabled = FALSE;
}

static ULONG AHI_LoadSound(UWORD sound, ULONG type, struct AHISampleInfo *info,
                           const struct AHIAudioCtrl *ctrl)
{
    (void)sound;
    (void)type;
    (void)info;
    assert(ctrl == (struct AHIAudioCtrl *)&audioctrl);
    return AHIE_OK;
}

static void AHI_UnloadSound(UWORD sound, const struct AHIAudioCtrl *ctrl)
{
    (void)sound;
    assert(ctrl == (struct AHIAudioCtrl *)&audioctrl);
}

static void AHI_SetSound(UWORD chan, UWORD sound, ULONG offset, LONG length,
                         const struct AHIAudioCtrl *ctrl, ULONG flags)
{
    (void)offset;
    (void)length;
    (void)flags;
    assert(ctrl == (struct AHIAudioCtrl *)&audioctrl);
    assert(ahi_disabled);
    ++set_sound_calls;
    last_set_sound_channel = chan;
    last_set_sound_id = sound;
}

static void AHI_Play(struct AHIAudioCtrl *ctrl, ...)
{
    va_list ap;
    assert(ctrl == (struct AHIAudioCtrl *)&audioctrl);
    assert(ahi_disabled);
    va_start(ap, ctrl);
    while (va_arg(ap, ULONG) != TAG_DONE) {
        (void)va_arg(ap, IPTR);
    }
    va_end(ap);
}

static void UpdateMasterVolume(struct AHIDevUnit *iounit, struct AHIBase *ahi_base)
{
    assert(iounit == &unit && ahi_base == &base && unit_locked);
}

static ULONG AHI_SampleFrameSize(ULONG type)
{
    assert(type == AHIST_M16S);
    return 2;
}

static void KPrintF(const char *format, ...)
{
    (void)format;
}

#define FreeVec free

static void TermIO(struct AHIRequest *request, struct AHIBase *ahi_base);
static void AddWriter(struct AHIRequest *ioreq, struct AHIDevUnit *iounit, struct AHIBase *AHIBase);
static void PlayRequest(int channel, struct AHIRequest *ioreq, struct AHIDevUnit *iounit, struct AHIBase *AHIBase);
static void RemPlayers(struct List *list, struct AHIDevUnit *iounit, struct AHIBase *AHIBase);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "devcommands.inc"
#pragma GCC diagnostic pop

static void setup(const char *name, UWORD channels)
{
    test_name = name;
    replies = 0;
    preempt_req = NULL;
    preempt_channel = 0;
    preempt_next_offset = (ULONG)FREE;
    set_sound_calls = 0;
    last_set_sound_channel = -1;
    last_set_sound_id = 0;
    unit_locked = FALSE;
    interrupts_disabled = FALSE;
    ahi_disabled = FALSE;
    port_locked = FALSE;

    memset(&unit, 0, sizeof(unit));
    memset(voices, 0, sizeof(voices));
    audioctrl.ac.ahiac_PlayerFreq = 50 << 16;
    audioctrl.ahiac_SubLib = &dummy_sublib;

    unit.Channels = channels;
    unit.Voices = voices;
    unit.AudioCtrl = (struct AHIAudioCtrl *)&audioctrl;
    unit.Master = &master;
    unit.SampleSignal = 3;
    for (UWORD i = 0; i < channels; ++i)
        voices[i].NextOffset = (ULONG)FREE;

    init_list((struct MinList *)&unit.Unit.unit_MsgPort.mp_MsgList);
    init_list((struct MinList *)&reply_port.mp_MsgList);
    init_list(&unit.ReadList);
    init_list(&unit.PlayingList);
    init_list(&unit.SilentList);
    init_list(&unit.WaitingList);
    init_list(&unit.RequestQueue);
}

static struct Extras *alloc_extras(UWORD channel, UWORD sound)
{
    struct Extras *ex = calloc(1, sizeof(*ex));

    assert(ex != NULL);
    ex->Channel = channel;
    ex->Sound = sound;
    ex->VolumeScale = 0x10000;
    return ex;
}

static struct AHIRequest make_write(BYTE pri, ULONG frames)
{
    struct AHIRequest r;

    memset(&r, 0, sizeof(r));
    r.ahir_Std.io_Unit = &unit.Unit;
    r.ahir_Std.io_Message.mn_ReplyPort = &reply_port;
    r.ahir_Std.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    r.ahir_Std.io_Message.mn_Node.ln_Pri = pri;
    r.ahir_Std.io_Command = CMD_WRITE;
    r.ahir_Std.io_Length = frames;
    r.ahir_Type = AHIST_M16S;
    r.ahir_Frequency = 44100;
    r.ahir_Volume = 0x10000;
    r.ahir_Position = 0x8000;
    r.ahir_Extras = (IPTR)alloc_extras(NOCHANNEL, AHI_NOSOUND);
    return r;
}

/*
 * Case 1: 2 voices. req1 is playing on voice 0 (Channel = 0). Voice 1 is FREE.
 * req2 arrives linked to req1; SoundFunc completes req1 right in NewWriter's
 * window before AHIsub_Disable(). AddWriter starts req2 on voice 1 (Channel = 1),
 * and req3 starts on voice 0. Later RethinkPlayers must NOT overwrite req2's
 * Channel back to 0 (or AbortIO(req2) silences voice 0 / req3 and leaves req2
 * running on voice 1!).
 */
static void test_race_wrong_voice_abort(void)
{
    struct AHIRequest req1 = make_write(0, 100);
    struct AHIRequest req2 = make_write(0, 100);
    struct AHIRequest req3 = make_write(0, 100);

    setup("linked write race: wrong voice on AbortIO", 2);

    GetExtras(&req1)->Channel = 0;
    GetExtras(&req1)->Sound = 0;
    unit.Sounds[0] = SOUND_IN_USE;
    voices[0].PlayingRequest = &req1;
    voices[0].NextOffset = (ULONG)PLAY;
    voices[0].Flags = VF_STARTED;
    append_node(&unit.PlayingList, &req1.ahir_Std.io_Message.mn_Node);

    /* req2 links to req1; SoundFunc will mark req1 written & MUTE voice 0 before AHIsub_Disable */
    req2.ahir_Link = &req1;
    preempt_req = &req1;
    preempt_channel = 0;
    preempt_next_offset = (ULONG)MUTE;

    NewWriter(&req2, &unit, &base);
    CHECK(req1.ahir_Link == NULL);
    CHECK(GetExtras(&req2)->Channel == 1);
    CHECK(contains(&unit.PlayingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(!contains(&unit.WaitingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(voices[1].QueuedRequest == &req2);

    /* Simulate next SoundFunc pass completing mute on voice 0 and req3 starting on voice 0 */
    voices[0].NextOffset = (ULONG)FREE;
    GetExtras(&req3)->Channel = 0;
    GetExtras(&req3)->Sound = 2;
    unit.Sounds[2] = SOUND_IN_USE;
    voices[0].PlayingRequest = &req3;
    voices[0].NextOffset = (ULONG)PLAY;
    append_node(&unit.PlayingList, &req3.ahir_Std.io_Message.mn_Node);

    RethinkPlayers(&unit, &base);
    CHECK(req1.ahir_Std.io_Message.mn_Node.ln_Type == NT_REPLYMSG);
    CHECK(req1.ahir_Std.io_Error == AHIE_OK);
    CHECK(contains(&unit.PlayingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(GetExtras(&req2)->Channel == 1);

    /* Aborting req2 must mute voice 1 (req2), never voice 0 (req3). */
    set_sound_calls = 0;
    CHECK(_DevAbortIO(&req2, &base) == 0);
    CHECK(set_sound_calls == 1);
    CHECK(last_set_sound_channel == 1);
    CHECK(last_set_sound_id == AHI_NOSOUND);
    CHECK(voices[0].PlayingRequest == &req3);

    CHECK(_DevAbortIO(&req3, &base) == 0);
}

/*
 * Case 2: 1 voice (busy MUTE during NewWriter fallback -> SilentList).
 * Without clearing req1->ahir_Link, RemPlayers pulls req2 out of SilentList
 * into PlayingList with Channel = 0 and no hardware voice playing it, leaving
 * req2 silent and never replied.
 */
static void test_race_silentlist_starvation(void)
{
    struct AHIRequest req1 = make_write(0, 100);
    struct AHIRequest req2 = make_write(0, 100);

    setup("linked write race: SilentList starvation", 1);

    GetExtras(&req1)->Channel = 0;
    GetExtras(&req1)->Sound = 0;
    unit.Sounds[0] = SOUND_IN_USE;
    voices[0].PlayingRequest = &req1;
    voices[0].NextOffset = (ULONG)PLAY;
    voices[0].Flags = VF_STARTED;
    append_node(&unit.PlayingList, &req1.ahir_Std.io_Message.mn_Node);

    req2.ahir_Link = &req1;
    preempt_req = &req1;
    preempt_channel = 0;
    preempt_next_offset = (ULONG)MUTE; /* still busy when AddWriter runs */

    NewWriter(&req2, &unit, &base);
    CHECK(req1.ahir_Link == NULL);
    CHECK(contains(&unit.SilentList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(GetExtras(&req2)->Channel == NOCHANNEL);

    RethinkPlayers(&unit, &base);
    CHECK(req1.ahir_Std.io_Message.mn_Node.ln_Type == NT_REPLYMSG);
    /* req2 must NOT be stranded on PlayingList with no voice active */
    CHECK(!contains(&unit.PlayingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(contains(&unit.SilentList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(GetExtras(&req2)->Channel == NOCHANNEL);

    /* Now voice 0 frees and next RethinkPlayers starts req2 from SilentList */
    voices[0].NextOffset = (ULONG)FREE;
    RethinkPlayers(&unit, &base);
    CHECK(contains(&unit.PlayingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(GetExtras(&req2)->Channel == 0);

    CHECK(_DevAbortIO(&req2, &base) == 0);
}

/*
 * Case 3: req2 (higher pri) finishes before req1 when RethinkPlayers scans
 * PlayingList. Without clearing req1->ahir_Link, RemPlayers tries to remove
 * an already-replied req2, reads NULL GetExtras(&req2), and re-enqueues it.
 */
static void test_race_finished_successor_before_remplayers(void)
{
    struct AHIRequest req1 = make_write(0, 100);
    struct AHIRequest req2 = make_write(10, 100); /* higher pri -> ahead in PlayingList */

    setup("linked write race: successor finishes first (NULL Extras deref)", 2);

    GetExtras(&req1)->Channel = 0;
    GetExtras(&req1)->Sound = 0;
    unit.Sounds[0] = SOUND_IN_USE;
    voices[0].PlayingRequest = &req1;
    voices[0].NextOffset = (ULONG)PLAY;
    voices[0].Flags = VF_STARTED;
    append_node(&unit.PlayingList, &req1.ahir_Std.io_Message.mn_Node);

    req2.ahir_Link = &req1;
    preempt_req = &req1;
    preempt_channel = 0;
    preempt_next_offset = (ULONG)MUTE;

    NewWriter(&req2, &unit, &base);
    CHECK(GetExtras(&req2)->Channel == 1);

    /* Both finish before RethinkPlayers runs; req2 is first in PlayingList */
    req2.ahir_Std.io_Command = AHICMD_WRITTEN;
    RethinkPlayers(&unit, &base);

    CHECK(replies == 2);
    CHECK(req1.ahir_Std.io_Message.mn_Node.ln_Type == NT_REPLYMSG);
    CHECK(req2.ahir_Std.io_Message.mn_Node.ln_Type == NT_REPLYMSG);
    CHECK(req2.ahir_Extras == 0);
    CHECK(!contains(&unit.PlayingList, &req2.ahir_Std.io_Message.mn_Node));
}

/*
 * Case 4: Normal linked write when predecessor has NOT finished yet.
 */
static void test_linked_normal_no_race(void)
{
    struct AHIRequest req1 = make_write(0, 100);
    struct AHIRequest req2 = make_write(0, 100);

    setup("normal linked write without race", 2);

    GetExtras(&req1)->Channel = 0;
    GetExtras(&req1)->Sound = 0;
    unit.Sounds[0] = SOUND_IN_USE;
    voices[0].PlayingRequest = &req1;
    voices[0].NextOffset = (ULONG)PLAY;
    voices[0].Flags = VF_STARTED;
    append_node(&unit.PlayingList, &req1.ahir_Std.io_Message.mn_Node);

    req2.ahir_Link = &req1;
    NewWriter(&req2, &unit, &base);
    CHECK(req1.ahir_Link == &req2);
    CHECK(req2.ahir_Link == NULL);
    CHECK(contains(&unit.WaitingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(voices[0].QueuedRequest == &req2);

    /* Later SoundFunc finishes req1 -> RethinkPlayers promotes req2 to voice 0 */
    req1.ahir_Std.io_Command = AHICMD_WRITTEN;
    voices[0].PlayingRequest = &req2;
    voices[0].QueuedRequest = NULL;
    RethinkPlayers(&unit, &base);

    CHECK(req1.ahir_Std.io_Message.mn_Node.ln_Type == NT_REPLYMSG);
    CHECK(contains(&unit.PlayingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(!contains(&unit.WaitingList, &req2.ahir_Std.io_Message.mn_Node));
    CHECK(GetExtras(&req2)->Channel == 0);

    CHECK(_DevAbortIO(&req2, &base) == 0);
}

int main(void)
{
    test_race_wrong_voice_abort();
    test_race_silentlist_starvation();
    test_race_finished_successor_before_remplayers();
    test_linked_normal_no_race();
    if (failures) {
        fprintf(stderr, "TOTAL FAILURES: %d\n", failures);
        return EXIT_FAILURE;
    }
    printf("PASS: 4/4 tests\n");
    return EXIT_SUCCESS;
}
