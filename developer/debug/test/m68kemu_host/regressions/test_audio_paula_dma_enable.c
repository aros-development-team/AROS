/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef uint32_t ULONG;
typedef uintptr_t IPTR, BPTR;
typedef int32_t LONG;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef bool BOOL;

#define TRUE true
#define FALSE false
#define VOID void
#define M68KEMU_MAX_IOREQS 16
#define M68KEMU_CHIP_END 0x200000
#define MEMF_PUBLIC 1
#define MEMF_CLEAR 2
#define IOF_QUICK 1
#define IOERR_OPENFAIL (-1)
#define IOERR_ABORTED (-2)
#define IOERR_NOCMD (-3)
#define IOERR_BADLENGTH (-4)
#define IOERR_BADADDRESS (-5)
#define ADIOERR_NOALLOCATION (-10)
#define ADIOERR_ALLOCFAILED (-11)
#define CMD_READ 2
#define CMD_WRITE 3
#define CMD_FLUSH 8
#define ADCMD_FREE 9
#define ADCMD_SETPREC 10
#define ADCMD_PERVOL 12
#define ADCMD_WAITCYCLE 14
#define ADCMD_ALLOCATE 32
#define ADIOF_PERVOL 16
#define ADIOF_NOWAIT 64
#define ADIOF_WRITEMESSAGE 128
#define NT_MSGPORT 4
#define NT_MESSAGE 5
#define NT_FREEMSG 6
#define NT_REPLYMSG 7
#define PA_SIGNAL 0
#define PA_IGNORE 2
#define IND_ADDHANDLER 9
#define IND_REMHANDLER 10
#define IND_WRITEEVENT 11
#define STOLEN_SIG 128
#define IONOERROR 0
#define UNIT_STOP 1
#define D(log)
#define timeval FixtureTimeVal

struct Device { int unused; };
struct Unit;
struct Task { ULONG tc_SigAlloc; };
struct Node { struct Node *next, *prev; UBYTE ln_Type; BYTE ln_Pri; };
struct List { struct Node root; };
struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags, mp_SigBit;
    struct Task *mp_SigTask;
    struct List mp_MsgList;
};
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct IORequest {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
};
struct IOStdReq { ULONG io_Actual, io_Length, io_Offset; APTR io_Data; };
struct IOAudio {
    struct IORequest ioa_Request;
    WORD ioa_AllocKey;
    UBYTE *ioa_Data;
    ULONG ioa_Length;
    UWORD ioa_Period, ioa_Volume, ioa_Cycles;
    struct Message ioa_WriteMsg;
};
struct timeval { ULONG tv_secs, tv_micro; };
struct timerequest { struct timeval tr_time; };
struct EClockVal { ULONG ev_hi, ev_lo; };
struct InputEvent {
    struct InputEvent *ie_NextEvent;
    BYTE ie_Class, ie_SubClass;
    UWORD ie_Code, ie_Qualifier;
    union { ULONG xy; } ie_position;
    WORD ie_X, ie_Y;
    struct timeval ie_TimeStamp;
};


struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL trace_calls;
    struct M68KPaula *paula;
};

static void bug(const char *format, ...) {}

static struct Task task;
static struct Device audio;
static struct IOAudio *playing;
static struct IORequest *last_begin;
static ULONG starts, replies, aborts, bad_unlinks;
static ULONG last_period, last_volume, last_cycles, last_length;
static UBYTE last_flags;
static BYTE last_priority;
static bool force_async_allocate;

static void NEWLIST(struct List *list) { list->root.next = list->root.prev = &list->root; }
static void AddTail(struct List *list, struct Node *node)
{
    struct Node *root = &list->root;
    node->prev = root->prev;
    node->next = root;
    root->prev->next = node;
    root->prev = node;
}
static void Remove(struct Node *node)
{
    if (!node->next || !node->prev)
    {
        bad_unlinks++;
        return;
    }
    node->next->prev = node->prev;
    node->prev->next = node->next;
    node->next = node->prev = NULL;
}
static struct Node *RemHead(struct List *list)
{
    struct Node *node = list->root.next;
    if (node == &list->root) return NULL;
    Remove(node);
    return node;
}
static struct Message *GetMsg(struct MsgPort *port)
{
    return (struct Message *)RemHead(&port->mp_MsgList);
}
static void ReplyMsg(struct Message *msg)
{
    if (msg->mn_ReplyPort)
    {
        msg->mn_Node.ln_Type = NT_REPLYMSG;
        AddTail(&msg->mn_ReplyPort->mp_MsgList, &msg->mn_Node);
    }
    else
        msg->mn_Node.ln_Type = NT_FREEMSG;
    replies++;
}

static APTR AllocVec(size_t size, ULONG flags) { return calloc(1, size); }
static void FreeVec(APTR ptr) { free(ptr); }
static APTR AllocMem(size_t size, ULONG flags) { return AllocVec(size, flags); }
static void FreeMem(APTR ptr, size_t size) { FreeVec(ptr); }
static struct Task *FindTask(CONST_STRPTR name) { return &task; }
static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *port = AllocVec(sizeof(*port), MEMF_CLEAR);
    NEWLIST(&port->mp_MsgList);
    port->mp_SigTask = &task;
    return port;
}
static void DeleteMsgPort(struct MsgPort *port) { free(port); }
static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}
static struct IORequest *CheckIO(struct IORequest *io)
{
    return (io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE ? io : NULL;
}
static ULONG Wait(ULONG mask) { (void)mask; abort(); }
static BYTE WaitIO(struct IORequest *io)
{
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        Remove(&io->io_Message.mn_Node);
    return io->io_Error;
}
static LONG AbortIO(struct IORequest *io)
{
    aborts++;
    io->io_Error = IOERR_ABORTED;
    ReplyMsg(&io->io_Message);
    return 0;
}
static void BeginIO(struct IORequest *io)
{
    struct IOAudio *ia = (struct IOAudio *)io;
    last_flags = io->io_Flags;
    last_priority = io->io_Message.mn_Node.ln_Pri;
    last_begin = io;
    io->io_Error = 0;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (io->io_Command == CMD_WRITE)
    {
        io->io_Flags &= ~IOF_QUICK;
        last_period = ia->ioa_Period;
        last_volume = ia->ioa_Volume;
        last_cycles = ia->ioa_Cycles;
        last_length = ia->ioa_Length;
        starts++;
        if (io->io_Flags & ADIOF_WRITEMESSAGE)
            ReplyMsg(&ia->ioa_WriteMsg);
        return;
    }
    if (io->io_Command == ADCMD_ALLOCATE && force_async_allocate)
    {
        io->io_Unit = NULL;
        io->io_Flags &= ~IOF_QUICK;
        return;
    }
    if (io->io_Command == CMD_READ)
        ia->ioa_Data = (UBYTE *)playing;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);
}
static void SendIO(struct IORequest *io) { io->io_Flags = 0; BeginIO(io); }
static BYTE DoIO(struct IORequest *io) { io->io_Flags = IOF_QUICK; BeginIO(io); return io->io_Error; }


#include "audio_bridge.inc"

static unsigned checks, failures;
#define CHECK(test) do { \
    checks++; \
    if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); failures++; } \
} while (0)


int main(void)
{
    struct M68KEmuContext ctx = { .mem_size = M68KEMU_CHIP_END + 4096 };
    struct IOAudio owner = { .ioa_AllocKey = 17 };
    ULONG before;

    ctx.mem = calloc(1, ctx.mem_size);
    if (!ctx.mem)
        return EXIT_FAILURE;
    owner.ioa_Request.io_Device = &audio;
    owner.ioa_Request.io_Unit = (struct Unit *)(IPTR)1;
    m68k_paula_attach(&ctx, &owner.ioa_Request);

    m68k_paula_write(&ctx, PAULA_AUD0 + 2, 0x100);
    m68k_paula_write(&ctx, PAULA_AUD0 + 4, 6);
    m68k_paula_write(&ctx, PAULA_DMACON, 0x8001);
    CHECK(starts == 1 && last_length == 12 && last_cycles == 1);
    CHECK(last_flags == ADIOF_PERVOL);
    CHECK(m68k_paula_dmacon(&ctx) == 0x0201);
    m68k_paula_write(&ctx, PAULA_DMACON, 0x8201);
    CHECK(starts == 1);
    m68k_paula_write(&ctx, PAULA_DMACON, 0x0200);
    CHECK(aborts == 1);
    CHECK(m68k_paula_dmacon(&ctx) == 1);
    m68k_paula_attach(&ctx, &owner.ioa_Request);
    CHECK(m68k_paula_dmacon(&ctx) == 1);
    m68k_paula_write(&ctx, PAULA_DMACON, 0x8200);
    CHECK(starts == 2);
    CHECK(m68k_paula_dmacon(&ctx) == 0x0201);

    m68k_paula_write(&ctx, PAULA_DMACON, 1);
    m68k_paula_write(&ctx, PAULA_AUD0, 0x001f);
    m68k_paula_write(&ctx, PAULA_AUD0 + 2, 0xfffc);
    m68k_paula_write(&ctx, PAULA_AUD0 + 4, 3);
    before = starts;
    m68k_paula_write(&ctx, PAULA_DMACON, 0x8201);
    CHECK(starts == before); /* 6 bytes starting 4 bytes below chip RAM end. */
    m68k_paula_write(&ctx, PAULA_AUD0 + 4, 0);
    CHECK(starts == before); /* A zero register means 65536 words. */
    m68k_paula_write(&ctx, PAULA_AUD0 + 4, 2);
    CHECK(starts == before + 1 && last_length == 4 && last_cycles == 0);

    m68k_paula_free(&ctx);
    CHECK(ctx.paula == NULL && bad_unlinks == 0);
    free(ctx.mem);

    printf("%u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
