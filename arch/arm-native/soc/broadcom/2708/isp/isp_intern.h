/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef ISP_INTERN_H
#define ISP_INTERN_H

#include <exec/devices.h>
#include <exec/semaphores.h>
#include <exec/lists.h>
#include <hardware/bcm2708_video.h>
#include <hardware/vcmmal.h>

struct ISPBase
{
    struct Device ib_Device;
};

/* Queues: Bayer in, YUV out, statistics out */
#define Q_OUT       0
#define Q_CAP       1
#define Q_META      2
#define NUM_QUEUES  3

/* A queued VCMD_QBUF */
struct ISPBuf
{
    struct MinNode node;
    struct VCMMALBuffer b;
    struct IOStdReq *io;
    struct VideoBuffer *vb;
    ULONG q;
    BOOL lost;                          /* replied, the VideoCore still has it */
};

/* One per OpenDevice(): an ISP instance */
struct ISPUnit
{
    struct Unit iu_Unit;

    struct SignalSemaphore op_lock;     /* serialises commands */
    struct SignalSemaphore lock;        /* lists and counters */

    struct VCMMAL *mmal;
    struct VCMMALComponent *comp;
    BOOL enabled;                       /* the component */

    struct VideoFormat fmt[NUM_QUEUES];
    ULONG count[NUM_QUEUES];
    struct MinList wait[NUM_QUEUES];    /* queued while the queue is off */
    ULONG busy[NUM_QUEUES];             /* with the VideoCore */
    struct MinList sent[NUM_QUEUES];    /* the same buffers */
    struct MinList lost;                /* never returned; freed on close */
    BOOL streaming[NUM_QUEUES];
    BOOL aborting[NUM_QUEUES];
    ULONG sequence[NUM_QUEUES];

    LONG rgain, bgain, dgain;           /* x1000 */
    ULONG ls_handle;                    /* lens shading table, VideoCore memory */
    volatile UWORD *ls_table;
};

#endif /* ISP_INTERN_H */
