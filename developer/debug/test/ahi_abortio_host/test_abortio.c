/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ahi_device.h>
#include <exec/errors.h>

static struct AHIDevUnit unit;
static struct AHIBase base;
static struct MsgPort reply_port;
static struct Task master;
static unsigned int replies;
static BOOL unit_locked;
static BOOL interrupts_disabled;
static BOOL port_locked;
static const char *test_name;
static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s: %s\n", test_name, #condition); \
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

struct Node *FindNode(struct List *list, struct Node *node)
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
    assert(((struct AHIRequest *)message)->ahir_Std.io_Error == IOERR_ABORTED);
    node->ln_Type = NT_REPLYMSG;
    append_node((struct MinList *)&reply_port.mp_MsgList, node);
    ++replies;
}

void AHIObtainSemaphore(struct SignalSemaphore *lock)
{
    assert(lock == &unit.Lock && !unit_locked);
    unit_locked = TRUE;
}

void AHIReleaseSemaphore(struct SignalSemaphore *lock)
{
    assert(lock == &unit.Lock && unit_locked);
    assert(!interrupts_disabled && !port_locked);
    unit_locked = FALSE;
}

static void Signal(struct Task *task, ULONG signals)
{
    assert(task == &master && unit_locked);
    task->signals |= signals;
}

/* Master does not call the Exec stubs for unit port exclusion. */
void Disable(void)
{
    assert(unit_locked && !interrupts_disabled);
    interrupts_disabled = TRUE;
}

void Enable(void)
{
    assert(interrupts_disabled && !port_locked);
    interrupts_disabled = FALSE;
}

#ifdef __AROSEXEC_SMP__
APTR OpenResource(const char *name)
{
    assert(strcmp(name, "execlock.resource") == 0);
    return &port_locked;
}

void obtain_lock(APTR resource, spinlock_t *lock, ULONG mode, ULONG flags)
{
    assert(resource == &port_locked && lock == &unit.Unit.unit_MsgPort.mp_SpinLock);
    assert(mode == SPINLOCK_MODE_WRITE && flags == 0);
    assert(interrupts_disabled && !port_locked);
    port_locked = TRUE;
}

void release_lock(APTR resource, spinlock_t *lock, ULONG flags)
{
    assert(resource == &port_locked && lock == &unit.Unit.unit_MsgPort.mp_SpinLock);
    assert(flags == 0 && interrupts_disabled && port_locked);
    port_locked = FALSE;
}

#define ObtainLock(lock, mode, flags) obtain_lock(ExecLockBase, lock, mode, flags)
#define ReleaseLock(lock, flags) release_lock(ExecLockBase, lock, flags)
#endif

/* Audio hardware is outside this fixture. TermIO runs with 16-bit mono samples. */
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
#define AHIsub_Disable(ctrl) ((void)(ctrl), abort())
#define AHIsub_Enable(ctrl) ((void)(ctrl), abort())
#define AHI_SetSound(channel, sound, offset, length, ctrl, flags) ((void)(ctrl), abort())
#define AHI_UnloadSound(sound, ctrl) ((void)(sound), (void)(ctrl), abort())

static void TermIO(struct AHIRequest *request, struct AHIBase *ahi_base);
/* TermIO compares its signed sound index with the unsigned AHI_NOSOUND. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
/* UpdateSilentPlayers takes an unused AHIBase argument. */
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "devcommands.inc"
#pragma GCC diagnostic pop

static void setup(const char *name)
{
    test_name = name;
    replies = 0;
    init_list((struct MinList *)&unit.Unit.unit_MsgPort.mp_MsgList);
    init_list((struct MinList *)&reply_port.mp_MsgList);
    init_list(&unit.ReadList);
    init_list(&unit.PlayingList);
    init_list(&unit.SilentList);
    init_list(&unit.WaitingList);
}

static struct AHIRequest make_request(UWORD command)
{
    struct AHIRequest request = {0};

    request.ahir_Std.io_Unit = &unit.Unit;
    request.ahir_Std.io_Message.mn_ReplyPort = &reply_port;
    request.ahir_Std.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    request.ahir_Std.io_Command = command;
    request.ahir_Std.io_Actual = 13;
    request.ahir_Type = AHIST_M16S;
    return request;
}

static void check_reply(const struct AHIRequest *request, ULONG actual)
{
    CHECK(replies == 1);
    CHECK(request->ahir_Std.io_Message.mn_Node.ln_Type == NT_REPLYMSG);
    CHECK(request->ahir_Std.io_Error == IOERR_ABORTED);
    CHECK(request->ahir_Std.io_Actual == actual);
    CHECK(contains((struct MinList *)&reply_port.mp_MsgList,
                   &request->ahir_Std.io_Message.mn_Node));
}

static void test_queued(const char *name, UWORD command)
{
    struct AHIRequest request = make_request(command);
    struct AHIRequest first = make_request(CMD_WRITE);
    struct AHIRequest last = make_request(CMD_WRITE);
    struct Node *node = &request.ahir_Std.io_Message.mn_Node;
    struct Node *first_node = &first.ahir_Std.io_Message.mn_Node;
    struct Node *last_node = &last.ahir_Std.io_Message.mn_Node;
    struct List *port_list = &unit.Unit.unit_MsgPort.mp_MsgList;

    setup(name);
    append_node((struct MinList *)port_list, first_node);
    append_node((struct MinList *)port_list, node);
    append_node((struct MinList *)port_list, last_node);

    CHECK(_DevAbortIO(&request, &base) == 0);
    CHECK(!contains((struct MinList *)port_list, node));
    CHECK(port_list->lh_Head == first_node && port_list->lh_TailPred == last_node);
    CHECK(first_node->ln_Succ == last_node && last_node->ln_Pred == first_node);
    check_reply(&request, 0);

    if (node->ln_Type == NT_REPLYMSG) {
        CHECK(_DevAbortIO(&request, &base) == 0);
        check_reply(&request, 0);
    }
}

static void test_active(const char *name, struct MinList *list, UWORD command,
                        ULONG actual)
{
    struct AHIRequest request = make_request(command);
    struct AHIRequest other = make_request(command);
    struct Node *node = &request.ahir_Std.io_Message.mn_Node;
    struct Node *other_node = &other.ahir_Std.io_Message.mn_Node;

    setup(name);
    if (command != CMD_READ)
        other.ahir_Link = &request;
    append_node(list, other_node);
    append_node(list, node);

    CHECK(_DevAbortIO(&request, &base) == 0);
    CHECK(!contains(list, node));
    CHECK(list->mlh_Head == (struct MinNode *)other_node);
    CHECK(list->mlh_TailPred == (struct MinNode *)other_node);
    CHECK(other.ahir_Link == NULL);
    CHECK(other_node->ln_Type == NT_MESSAGE);
    CHECK(request.ahir_Std.io_Command == (command == CMD_READ ? CMD_READ : CMD_WRITE));
    check_reply(&request, actual);
}

static void test_already_replied(void)
{
    struct AHIRequest request = make_request(CMD_WRITE);
    struct Node *node = &request.ahir_Std.io_Message.mn_Node;

    setup("already replied");
    node->ln_Type = NT_REPLYMSG;
    append_node((struct MinList *)&reply_port.mp_MsgList, node);

    CHECK(_DevAbortIO(&request, &base) == 0);
    CHECK(replies == 0);
    CHECK(node->ln_Type == NT_REPLYMSG);
    CHECK(request.ahir_Std.io_Error == 0);
    CHECK(request.ahir_Std.io_Actual == 13);
    CHECK(reply_port.mp_MsgList.lh_Head == node && reply_port.mp_MsgList.lh_TailPred == node);
}

/* A write that got no channel: WriteCmd has turned its length into frames. */
static struct AHIRequest make_silent(ULONG frequency, ULONG frames)
{
    struct AHIRequest request = make_request(CMD_WRITE);

    request.ahir_Frequency = frequency;
    request.ahir_Std.io_Actual = 0;
    request.ahir_Std.io_Length = frames;
    return request;
}

static void test_silent_playback(void)
{
    /* AllocHardware uses the default 50 Hz player callback. */
    static struct AHIPrivAudioCtrl audioctrl = { .ac.ahiac_PlayerFreq = 50 << 16 };
    /* 19200 bytes of 16-bit mono audio are 9600 frames. */
    struct AHIRequest request = make_silent(48000, 19200 / AHI_SampleFrameSize(AHIST_M16S));

    setup("silent playback at 50 Hz");
    unit.AudioCtrl = (struct AHIAudioCtrl *)&audioctrl;
    unit.Master = &master;
    unit.SampleSignal = 3;
    append_node(&unit.SilentList, &request.ahir_Std.io_Message.mn_Node);

    AHIObtainSemaphore(&unit.Lock);
    for (unsigned int tick = 0; tick < 9; ++tick)
        UpdateSilentPlayers(&unit, &base);
    CHECK(request.ahir_Std.io_Command == CMD_WRITE);
    CHECK(master.signals == 0);

    /* A sounding request takes 200 ms, or ten player ticks. */
    UpdateSilentPlayers(&unit, &base);
    AHIReleaseSemaphore(&unit.Lock);
    CHECK(request.ahir_Std.io_Actual == request.ahir_Std.io_Length);
    CHECK(request.ahir_Std.io_Command == AHICMD_WRITTEN);
    CHECK(master.signals == (1UL << unit.SampleSignal));
}

static void test_silent_without_hardware(void)
{
    struct AHIRequest request = make_silent(48000, 9600);

    setup("silent request with no hardware");
    unit.AudioCtrl = NULL;
    unit.Master = &master;
    unit.SampleSignal = 3;
    master.signals = 0;
    append_node(&unit.SilentList, &request.ahir_Std.io_Message.mn_Node);

    /* Nothing calls the player any more, so a late update counts nothing. */
    AHIObtainSemaphore(&unit.Lock);
    UpdateSilentPlayers(&unit, &base);
    AHIReleaseSemaphore(&unit.Lock);
    CHECK(request.ahir_Std.io_Actual == 0);
    CHECK(request.ahir_Std.io_Command == CMD_WRITE);
    CHECK(master.signals == 0);
}

int main(void)
{
    test_queued("queued write", CMD_WRITE);
    test_queued("queued read", CMD_READ);
    test_queued("queued start", CMD_START);
    test_queued("queued reset", CMD_RESET);
    test_active("playing write", &unit.PlayingList, AHICMD_WRITTEN, 26);
    test_active("silent write", &unit.SilentList, CMD_WRITE, 26);
    test_active("waiting write", &unit.WaitingList, CMD_WRITE, 26);
    test_active("active read", &unit.ReadList, CMD_READ, 13);
    test_already_replied();
    test_silent_playback();
    test_silent_without_hardware();
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
