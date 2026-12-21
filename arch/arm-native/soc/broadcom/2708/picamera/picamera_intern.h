/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef PICAMERA_INTERN_H
#define PICAMERA_INTERN_H

#include <exec/libraries.h>
#include <exec/ports.h>
#include <exec/semaphores.h>
#include <dos/dosextens.h>

/* A picture asked of the stream process */
struct PCReq
{
    struct Message pr_Msg;
    ULONG pr_Width, pr_Height;          /* RGB24, rows of pr_Width * 3 */
    UBYTE *pr_RGB;
    ULONG pr_Stamp;                     /* ticks, when the stream process took it */
    BOOL pr_OK;
};

/* One VHI_METHOD_OPEN */
struct PCHandle
{
    ULONG ph_ColorMode;
};

struct PiCamBase
{
    struct Library pb_Lib;
    struct SignalSemaphore pb_Lock;     /* pb_Port */
    struct MsgPort *pb_Port;            /* the stream process's, NULL when none runs */
    char pb_Card[48];
};

#endif /* PICAMERA_INTERN_H */
