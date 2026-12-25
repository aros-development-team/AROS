/*
     Copyright 2010-2026, The AROS Development Team. All rights reserved.
 */

/*
 * audio.device
 *
 * by Nexus Development 2003
 * coded by Emanuele Cesaroni
 *
 * $Id$
 */

#ifndef LIBDATA_H
#define LIBDATA_H

#include <exec/errors.h>
#include <exec/devices.h>
#include <devices/audio.h>
#include <devices/ahi.h>
#include <clib/alib_protos.h>
#include <proto/exec.h>

// Internal flags
#define ADIOB_REPLYDEV		0
#define ADIOF_REPLYDEV		(1<<0)

#define DEVB_DELEXP		0
#define DEVF_DELEXP		(1<<0)

struct audiobase
{
    struct Device Dev;
    UWORD DevState;
    ULONG OpenCount;
    BOOL Expunging;
};

//////////////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////////

// names etc..

#define	PROCESS_STACK	160000

#define  OKEY        1
#define  KEYO        0
#define  IONOERROR   0
#define  MEM_TYPE    MEMF_PUBLIC|MEMF_CLEAR    // the mem i will alloc. Do not modify the list needs a CLEAR.

// Structures of ESYSTEM list of nodes
struct enode
{
    struct enode *prec; // Previous in list.
    struct enode *next; // Next in list.
    unsigned long int size; // Total size of this struct. So sizeof(ENODE) + the size asked during enode_AllocNode().
    unsigned long int name; // A value (used as unique name) here freely usable for system researchs.
    signed char pri; // The priority used by enode_Enqueue(). It is freely usable before add that node into a list -127 to 127.
    signed char dummy_b; // Not used. Align.
    signed short dummy_w; // Not used. Align to long.
};
typedef struct enode ENODE;

// Structure EList
struct elist
{
    struct enode first_node;
    struct enode last_node;
    struct enode *firstnode; // This pointer is the ELIST pointer!!!
    struct enode *lastnode;
};
typedef struct elist ELIST;

// Input value for enode_AllocNode()
#define	ENODE_NONAME 			0
#define	ENODE_NOBODY			0

// Quitting mode for enode_FreeList() asked in enode_AllocList().
#define	ELIST_FREE			0		// Ask to enode_AllocList when enode_FreeList is called to free the enodes the list has.
#define	ELIST_SIMPLE			1		// No free the nodes they will be freed manually.
#define	ELIST_EMPTY			0		// Ask this to enode_AllocList() to get an empty list.

struct EmaSys
{
    ELIST *es_tasklist; // The task list to intercept them at each BeginIO.
    struct SignalSemaphore es_devsem; // the semaphore used by the device.
    struct SignalSemaphore es_submitsem;
    BOOL es_accepting;
};
typedef struct EmaSys ESYS;

extern ESYS emasys0;
extern ESYS *emasys;

struct AudioAck
{
    struct Task *task;
    BYTE signal;
    BOOL done;
};

struct TaskSys
{
    IPTR ts_workeraddr; /* Identity only. Exec can free the Task before the closer wakes. */
    struct AudioAck ts_start;
};
typedef struct TaskSys TSYS;

extern TSYS ematsys0;

void InitAudioAck(struct AudioAck *ack);
void WaitAudioAck(struct AudioAck *ack);
void SignalAudioAck(struct AudioAck *ack);

// Some extra commands.
#define		CMD_ABORTIO		1000			// This is my cmd for ioaborting.
#define		CMD_CLOSE		1001			// This is my cmd for closing slave process.
// Some unit states.
#define		UNIT_STOP		(1 << 0)		// This unit is stopped;

// Function protos

// Init system functions
BOOL InitESYS( VOID);
VOID FreeESYS( VOID);

// Init and end slave process routines.
BOOL InitSLAVE(void);
VOID FreeSLAVE(void);

// The main slave process.
LONG TaskBody(void);

// Protos for the ESYSTEM
ENODE *enode_AllocNode(unsigned long int nodesize, unsigned long int name);
VOID enode_FreeNode(ENODE *thenode);
ELIST *enode_AllocList(unsigned long int toalloc, unsigned long int mode);
VOID enode_FreeList(ELIST *thelist);
VOID enode_AddHead(ELIST *thelist, ENODE *thenode);
ENODE *enode_RemHead(ELIST *thelist);
VOID enode_AddTail(ELIST *thelist, ENODE *thenode);
ENODE *enode_RemTail(ELIST *thelist);
VOID enode_Remove(ENODE *thenode);
ENODE *enode_FindNode(ELIST *thelist, unsigned long int name);
ELIST *enode_FindListNode(ENODE *thenode);
VOID enode_Insert(ELIST *thelist, ENODE *insert, ENODE *before);
VOID enode_Enqueue(ELIST *thelist, ENODE *thenode);
ENODE *enode_GetHeadNode(ELIST *thelist);
ENODE *enode_GetTailNode(ELIST *thelist);
ENODE *enode_GetNextNode(ELIST *thelist, ENODE *thenode);
ENODE *enode_GetPrecNode(ELIST *thelist, ENODE *thenode);

#define AUDIO_MIX_RATE 44100
#define AUDIO_US_PER_SEC 1000000UL
#define AUDIO_CHUNK_US 25000UL
#define AUDIO_JOIN_US 2000UL
#define AUDIO_PIPELINE_US 40000UL
#define AUDIO_PRIMER_US (AUDIO_PIPELINE_US + AUDIO_CHUNK_US)
#define AUDIO_FRAMES(us) (((us) * AUDIO_MIX_RATE + AUDIO_US_PER_SEC - 1) / AUDIO_US_PER_SEC)
#define AUDIO_MIX_FRAMES AUDIO_FRAMES(AUDIO_CHUNK_US)
#define AUDIO_JOIN_FRAMES AUDIO_FRAMES(AUDIO_JOIN_US)
#define AUDIO_PRIMER_FRAMES AUDIO_FRAMES(AUDIO_PRIMER_US)
#define AUDIO_RING_CHUNKS 4
#define AUDIO_RING_FRAMES (AUDIO_RING_CHUNKS * AUDIO_MIX_FRAMES)
#define AUDIO_CLOSE_US (AUDIO_PRIMER_US + (AUDIO_RING_CHUNKS + 1) * AUDIO_CHUNK_US)
#define AUDIO_ABORT_RETRY_US 1000UL
#define AUDIO_CLOCK_SCALE 1000000000ULL
#define AUDIO_RATE_MILLIHZ (AUDIO_MIX_RATE * 1000UL)
#define AUDIO_CLOCK_CHUNKS 32

struct emaunit
{
    WORD eu_allockey;
    BYTE eu_pri;
    UBYTE eu_id, eu_status;
    ULONG eu_clock;
    const UBYTE *eu_data;
    ULONG eu_datalen, eu_len;
    ULONG eu_index, eu_fraction, eu_step;
    UWORD eu_volume, eu_cycles;
    UBYTE eu_cycleflags;
    UWORD eu_nextperiod, eu_nextvolume;
    struct IOAudio *eu_usingme;
    struct List eu_writewaitlist, eu_waitcyclelist;
    BOOL eu_join;
    UQUAD eu_end;
    WORD eu_mix[AUDIO_RING_FRAMES];
};
typedef struct emaunit EUNIT;

struct etask
{
    UWORD et_key;
    struct List et_locklist, et_allocatelist, et_writeacks;
    UBYTE et_heldlocks, et_unitmask;
    UWORD et_allocated;
    struct GfxBase *et_gfxbase;
    struct MsgPort *et_portunits, *et_portahi, *et_porttimer;
    struct AHIRequest *et_openahireq;
    struct timerequest *et_timer;
    struct Device *et_timerbase;
    EUNIT et_units[4];

    /* The ingress semaphore protects the clock anchor and inbox together. */
    UQUAD et_clock_time, et_clock_frame;
    ULONG et_clock_frac, et_clock_rate;

    /* Only the worker accesses the renderer, output slots and alarm. */
    UQUAD et_frame, et_pack, et_tail;
    BOOL et_stream, et_prime, et_fault_pending;
    BYTE et_fault;
    struct AHIRequest et_ahi[2];
    LONG et_output[2][AUDIO_PRIMER_FRAMES][2];
    UQUAD et_slot_end[2];
    UBYTE et_pending, et_last;
    UQUAD et_rate_time, et_rate_frame, et_rate_last;
    UQUAD et_alarm;
};
typedef struct etask ETASK;

extern ETASK *global_eta;

// Protos of commands called by the device.
VOID audio_ALLOCATE(struct IOAudio *audioio);
VOID audio_FREE(struct IOAudio *audioio);
VOID audio_LOCK(struct IOAudio *audioio);
VOID audio_FINISH(struct IOAudio *audioio);
VOID audio_PERVOL(struct IOAudio *audioio);
VOID audio_SETPREC(struct IOAudio *audioio);
VOID audio_WAITCYCLE(struct IOAudio *audioio);
VOID audio_READ(struct IOAudio *audioio);
VOID audio_WRITE(struct IOAudio *audioio);
VOID audio_UPDATE(struct IOAudio *audioio);
VOID audio_CLEAR(struct IOAudio *audioio);
VOID audio_STOP(struct IOAudio *audioio);
VOID audio_FLUSH(struct IOAudio *audioio);
VOID audio_RESET(struct IOAudio *audioio);
VOID audio_START(struct IOAudio *audioio);

LONG audio_ABORTIO(struct IOAudio *audioio);
VOID audio_CLOSE(void);
void audio_CloseChannels(struct IOAudio *audioio);

#endif /* LIBDATA_H */
