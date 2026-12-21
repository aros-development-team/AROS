/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef UNICAM_INTERN_H
#define UNICAM_INTERN_H

#include <exec/devices.h>
#include <exec/semaphores.h>
#include <exec/lists.h>
#include <exec/tasks.h>
#include <oop/oop.h>
#include <hardware/bcm2708_video.h>
#include <hidd/camerasensor.h>

/* A queued VCMD_QBUF */
struct UCBuf
{
    struct MinNode       node;
    struct IOStdReq     *io;
    struct VideoBuffer  *vb;
    ULONG                bus;           /* the buffer as Unicam addresses it */
    UQUAD                ts;            /* frame start, 0 = none yet */
    ULONG                seq;           /* the frame's number */
};

struct UnicamUnit
{
    struct Unit          uu_Unit;
    struct SignalSemaphore lock;        /* the command and the sensor */
    struct SignalSemaphore buflock;     /* free, cur, next, streaming */

    APTR                 mbmem;         /* mailbox message, 64-byte aligned */
    ULONG               *mb;
    OOP_Object          *bus;           /* hidd.i2c: the camera connector */
    OOP_Object          *sensor;
    OOP_MethodID         sensorMB;
    struct Library      *i2cLib, *sensorLib;

    ULONG                mode;
    struct CameraSensorMode m;
    ULONG                stride, size;

    struct MinList       free;          /* queued, not yet given to Unicam */
    struct UCBuf        *cur, *next;    /* being written, and latched at the next FS */
    APTR                 dummymem;
    ULONG                dummy;         /* bus address of the overflow page */
    BOOL                 streaming;

    struct Task         *task;
    struct Task         *owner;         /* for the task's start and end */
    APTR                 irq;
    volatile ULONG       irq_ista;      /* ISTA bits seen, a PI0 end as FEI */
    volatile UQUAD       irq_fs;        /* time of the last frame start */
    volatile ULONG       irq_frames;    /* frame starts since VCMD_STREAMON */
};

struct UnicamBase
{
    struct Device        ub_Device;
    struct UnicamUnit   *ub_Unit;       /* the one open, or NULL */
};

#endif /* UNICAM_INTERN_H */
