/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The camera pipeline: unicam.device frames through isp.device to
    YUV 4:2:0, with camctrl running on the statistics.
*/

#ifndef PIPELINE_H
#define PIPELINE_H

#include <exec/ports.h>
#include <hardware/bcm2708_video.h>

#include "camctrl.h"

#define PIPE_NRAW   4
#define PIPE_NCAP   3
#define PIPE_NMETA  2
#define PIPE_MAX_ERRORS 16                  /* then the buffers are dropped */
#define PIPE_BIG_FRAME  (16 << 20)          /* larger pictures get 2 + 2 buffers: VideoCore memory */

struct PipeBuf
{
    struct IOStdReq *io;
    struct VideoBuffer vb;
    APTR mem;
    ULONG memsize;
};

struct Pipe
{
    struct MsgPort *port;
    struct IOStdReq *camctl, *ispctl;
    BOOL camopen, ispopen, streaming;
    ULONG nraw, ncap, outstanding;
    ULONG inisp;                            /* raw frames with the ISP */
    struct PipeBuf raw[PIPE_NRAW];
    struct IOStdReq *rawisp[PIPE_NRAW];     /* the same memory, to the ISP */
    struct VideoBuffer rawispvb[PIPE_NRAW];
    struct PipeBuf cap[PIPE_NCAP], meta[PIPE_NMETA];
    struct VideoFormat rawfmt, capfmt;
    struct CamCtrl ctrl;
    struct CamCtrlOut co;
    BOOL ctrl_ready, af, ls;
    ULONG errors;                           /* failed buffers in a row */
    struct PipeBuf *ready;                  /* the newest picture, held */
    ULONG frames;                           /* pictures since start */
};

/* af: autofocus, ls: lens shading */
BOOL pipe_open(struct Pipe *p, BOOL af, BOOL ls);
void pipe_close(struct Pipe *p);
/* Stream sensor mode sw x sh, the ISP scaling to ow x oh in pixfmt (YUV420 or RGB24) */
BOOL pipe_start(struct Pipe *p, ULONG sw, ULONG sh, ULONG ow, ULONG oh, ULONG pixfmt, BOOL still);
void pipe_stop(struct Pipe *p);
/* Handle replies; TRUE when p->ready is a new picture */
BOOL pipe_handle(struct Pipe *p);

#endif
