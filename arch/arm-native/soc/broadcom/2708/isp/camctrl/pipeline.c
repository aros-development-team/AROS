/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The camera pipeline: unicam.device frames through isp.device to
    YUV 4:2:0, with camctrl running on the statistics.
*/

#include <hardware/bcm2835isp.h>
#include <exec/errors.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <string.h>

#include "pipeline.h"

/* Black level and gamma from libcamera's imx708_wide.json */
static const UWORD gamma_x[BCM2835_NUM_GAMMA_PTS] =
{
    0, 1024, 2048, 3072, 4096, 5120, 6144, 7168, 8192, 9216, 10240, 11264, 12288, 13312, 14336, 15360,
    16384, 18432, 20480, 22528, 24576, 26624, 28672, 30720, 32768, 36864, 40960, 45056, 49152, 53248,
    57344, 61440, 65535
};
static const UWORD gamma_y[BCM2835_NUM_GAMMA_PTS] =
{
    0, 5040, 9338, 12356, 15312, 18051, 20790, 23193, 25744, 27942, 30035, 32005, 33975, 35815, 37600,
    39168, 40642, 43379, 45749, 47753, 49621, 51253, 52698, 53796, 54876, 57012, 58656, 59954, 61183,
    62355, 63419, 64476, 65535
};

static BYTE do_cmd(struct IOStdReq *io, UWORD cmd, APTR data, ULONG len)
{
    io->io_Command = cmd;
    io->io_Data = data;
    io->io_Length = len;
    io->io_Flags = 0;
    return DoIO((struct IORequest *)io);
}

static void set_ctrl(struct IOStdReq *io, ULONG id, LONG value)
{
    struct VideoControl c = { id, value };

    do_cmd(io, VCMD_S_CTRL, &c, sizeof(c));
}

static LONG get_ctrl(struct IOStdReq *io, ULONG id)
{
    struct VideoControl c = { id, 0 };

    do_cmd(io, VCMD_G_CTRL, &c, sizeof(c));
    return c.value;
}

static void set_ext(struct IOStdReq *io, ULONG id, APTR data, ULONG size)
{
    struct VideoExtControl c = { id, size, data, { 0, 0 } };

    do_cmd(io, VCMD_S_EXT_CTRL, &c, sizeof(c));
}

static void queue(struct Pipe *p, struct IOStdReq *io, struct VideoBuffer *vb)
{
    io->io_Command = VCMD_QBUF;
    io->io_Data = vb;
    io->io_Length = sizeof(*vb);
    io->io_Flags = 0;
    SendIO((struct IORequest *)io);
    p->outstanding++;
}

/* A request on dev, a 32-byte aligned buffer below 1 GB */
static BOOL buf_init(struct Pipe *p, struct PipeBuf *b, struct IOStdReq *dev, ULONG type, ULONG size)
{
    if (!(b->io = CreateIORequest(p->port, sizeof(*b->io))) || !(b->mem = AllocMem(size + 32, MEMF_31BIT)))
        return FALSE;
    b->memsize = size + 32;
    b->io->io_Device = dev->io_Device;
    b->io->io_Unit = dev->io_Unit;
    memset(&b->vb, 0, sizeof(b->vb));
    b->vb.type = type;
    b->vb.data = (APTR)(((IPTR)b->mem + 31) & ~(IPTR)31);
    b->vb.length = size;
    return TRUE;
}

static void buf_free(struct PipeBuf *b)
{
    if (b->mem)
        FreeMem(b->mem, b->memsize);
    if (b->io)
        DeleteIORequest((struct IORequest *)b->io);
    memset(b, 0, sizeof(*b));
}

/* camctrl's settings to the sensor, ISP and lens */
static void apply(struct Pipe *p)
{
    struct CamCtrlOut *o = &p->co;

    if (o->sensor_changed)
    {
        set_ctrl(p->camctl, VIDEO_CID_EXPOSURE, o->exposure);
        set_ctrl(p->camctl, VIDEO_CID_ANALOGUE_GAIN, o->again);
    }
    if (o->isp_changed)
    {
        set_ctrl(p->ispctl, VIDEO_CID_RED_BALANCE, o->rgain);
        set_ctrl(p->ispctl, VIDEO_CID_BLUE_BALANCE, o->bgain);
        set_ctrl(p->ispctl, VIDEO_CID_DIGITAL_GAIN, o->dgain);
        set_ext(p->ispctl, VIDEO_CID_BCM2835_ISP_CC_MATRIX, &o->ccm, sizeof(o->ccm));
    }
    if (o->ls_changed && p->ls)
        set_ext(p->ispctl, VIDEO_CID_BCM2835_ISP_LENS_SHADING, &o->ls, sizeof(o->ls));
    if (o->lens_changed)
        set_ctrl(p->camctl, VIDEO_CID_FOCUS_ABSOLUTE, o->lens);
}

BOOL pipe_open(struct Pipe *p, BOOL af, BOOL ls)
{
    memset(p, 0, sizeof(*p));
    p->af = af;
    p->ls = ls;
    if (!(p->port = CreateMsgPort()) || !(p->camctl = CreateIORequest(p->port, sizeof(*p->camctl)))
        || !(p->ispctl = CreateIORequest(p->port, sizeof(*p->ispctl))))
        return FALSE;
    p->camopen = !OpenDevice("unicam.device", 0, (struct IORequest *)p->camctl, 0);
    return p->camopen;
}

void pipe_close(struct Pipe *p)
{
    pipe_stop(p);
    if (p->camopen)
        CloseDevice((struct IORequest *)p->camctl);
    if (p->ispctl)
        DeleteIORequest((struct IORequest *)p->ispctl);
    if (p->camctl)
        DeleteIORequest((struct IORequest *)p->camctl);
    if (p->port)
        DeleteMsgPort(p->port);
}

BOOL pipe_start(struct Pipe *p, ULONG sw, ULONG sh, ULONG ow, ULONG oh, ULONG pixfmt, BOOL still)
{
    struct VideoFormat metafmt;
    struct VideoRequestBuffers req;
    struct CamCtrlMode mode;
    struct VideoQueryControl exp;
    struct VideoCapability cap;
    ULONG i;

    /* A fresh ISP each time: the formats change */
    if (OpenDevice("isp.device", 0, (struct IORequest *)p->ispctl, 0))
        return FALSE;
    p->ispopen = TRUE;
    p->frames = 0;
    p->inisp = 0;
    p->errors = 0;
    p->ready = NULL;
    p->nraw = still ? 2 : PIPE_NRAW;
    p->ncap = still ? 2 : PIPE_NCAP;

    memset(&p->rawfmt, 0, sizeof(p->rawfmt));
    p->rawfmt.type = VIDEO_BUF_TYPE_CAPTURE;
    p->rawfmt.width = sw;
    p->rawfmt.height = sh;
    if (do_cmd(p->camctl, VCMD_S_FMT, &p->rawfmt, sizeof(p->rawfmt)))
        goto fail;
    p->rawfmt.type = VIDEO_BUF_TYPE_OUTPUT;
    memset(&p->capfmt, 0, sizeof(p->capfmt));
    p->capfmt.type = VIDEO_BUF_TYPE_CAPTURE;
    p->capfmt.width = ow;
    p->capfmt.height = oh;
    p->capfmt.pixelformat = pixfmt;
    memset(&metafmt, 0, sizeof(metafmt));
    metafmt.type = VIDEO_BUF_TYPE_META_CAPTURE;
    if (do_cmd(p->ispctl, VCMD_S_FMT, &p->rawfmt, sizeof(p->rawfmt))
        || do_cmd(p->ispctl, VCMD_S_FMT, &p->capfmt, sizeof(p->capfmt))
        || do_cmd(p->ispctl, VCMD_S_FMT, &metafmt, sizeof(metafmt)))
        goto fail;
    if (p->capfmt.sizeimage > PIPE_BIG_FRAME)
        p->nraw = p->ncap = 2;

    /* Controls, carried over from the last mode; the sensor is in the new one */
    sw = p->rawfmt.width;
    sh = p->rawfmt.height;
    exp.id = VIDEO_CID_EXPOSURE;
    if (do_cmd(p->camctl, VCMD_QUERYCTRL, &exp, sizeof(exp)))
        goto fail;
    mode.line_us = (sw + get_ctrl(p->camctl, VIDEO_CID_HBLANK)) * 1e6 / get_ctrl(p->camctl, VIDEO_CID_PIXEL_RATE);
    mode.exp_min = exp.minimum;
    mode.exp_max = exp.maximum;
    mode.width = sw;
    mode.height = sh;
    if (!p->ctrl_ready)
    {
        /* the sensor's model is the card */
        memset(&cap, 0, sizeof(cap));
        do_cmd(p->camctl, VCMD_QUERYCAP, &cap, sizeof(cap));
        camctrl_init(&p->ctrl, &mode, cap.card, p->af, &p->co);
    }
    else
        camctrl_set_mode(&p->ctrl, &mode, &p->co);
    p->ctrl_ready = TRUE;
    camctrl_hold_focus(&p->ctrl, still);
    {
        struct bcm2835_isp_black_level bl = { 1, 4096, 4096, 4096, { 0, 0 } };
        struct bcm2835_isp_dpc dpc = { 1, DPC_MODE_NORMAL };
        struct bcm2835_isp_gamma gm;

        gm.enabled = 1;
        memcpy(gm.x, gamma_x, sizeof(gm.x));
        memcpy(gm.y, gamma_y, sizeof(gm.y));
        set_ext(p->ispctl, VIDEO_CID_BCM2835_ISP_BLACK_LEVEL, &bl, sizeof(bl));
        set_ext(p->ispctl, VIDEO_CID_BCM2835_ISP_GAMMA, &gm, sizeof(gm));
        set_ext(p->ispctl, VIDEO_CID_BCM2835_ISP_DPC, &dpc, sizeof(dpc));
    }
    apply(p);

    /* Buffers */
    for (i = 0; i < p->nraw; i++)
    {
        if (!buf_init(p, &p->raw[i], p->camctl, VIDEO_BUF_TYPE_CAPTURE, p->rawfmt.sizeimage)
            || !(p->rawisp[i] = CreateIORequest(p->port, sizeof(*p->rawisp[i]))))
            goto fail;
        p->rawisp[i]->io_Device = p->ispctl->io_Device;
        p->rawisp[i]->io_Unit = p->ispctl->io_Unit;
    }
    for (i = 0; i < p->ncap; i++)
        if (!buf_init(p, &p->cap[i], p->ispctl, VIDEO_BUF_TYPE_CAPTURE, p->capfmt.sizeimage))
            goto fail;
    for (i = 0; i < PIPE_NMETA; i++)
        if (!buf_init(p, &p->meta[i], p->ispctl, VIDEO_BUF_TYPE_META_CAPTURE, metafmt.sizeimage))
            goto fail;
    req.type = VIDEO_BUF_TYPE_CAPTURE;
    req.count = p->nraw;
    do_cmd(p->camctl, VCMD_REQBUFS, &req, sizeof(req));
    req.count = p->ncap;
    do_cmd(p->ispctl, VCMD_REQBUFS, &req, sizeof(req));

    for (i = 0; i < p->nraw; i++)
        queue(p, p->raw[i].io, &p->raw[i].vb);
    for (i = 0; i < p->ncap; i++)
        queue(p, p->cap[i].io, &p->cap[i].vb);
    for (i = 0; i < PIPE_NMETA; i++)
        queue(p, p->meta[i].io, &p->meta[i].vb);
    p->streaming = TRUE;
    if (do_cmd(p->ispctl, VCMD_STREAMON, NULL, VIDEO_BUF_TYPE_OUTPUT)
        || do_cmd(p->ispctl, VCMD_STREAMON, NULL, VIDEO_BUF_TYPE_CAPTURE)
        || do_cmd(p->ispctl, VCMD_STREAMON, NULL, VIDEO_BUF_TYPE_META_CAPTURE)
        || do_cmd(p->camctl, VCMD_STREAMON, NULL, VIDEO_BUF_TYPE_CAPTURE))
        goto fail;
    return TRUE;

fail:
    pipe_stop(p);
    return FALSE;
}

void pipe_stop(struct Pipe *p)
{
    ULONG i;

    if (p->streaming)
    {
        ULONG ticks;

        p->streaming = FALSE;
        do_cmd(p->camctl, VCMD_STREAMOFF, NULL, VIDEO_BUF_TYPE_CAPTURE);
        /* let the ISP finish what it has: it keeps an output buffer if stopped mid-frame */
        for (ticks = 0; p->inisp && (ticks < TICKS_PER_SECOND); ticks++)
        {
            pipe_handle(p);
            if (p->inisp)
                Delay(1);
        }
        Delay(2);
        do_cmd(p->ispctl, VCMD_STREAMOFF, NULL, VIDEO_BUF_TYPE_OUTPUT);
        do_cmd(p->ispctl, VCMD_STREAMOFF, NULL, VIDEO_BUF_TYPE_CAPTURE);
        do_cmd(p->ispctl, VCMD_STREAMOFF, NULL, VIDEO_BUF_TYPE_META_CAPTURE);
    }
    /* every queued request comes back, done or aborted */
    while (p->outstanding)
    {
        WaitPort(p->port);
        while (GetMsg(p->port))
            p->outstanding--;
    }
    if (p->ispopen)
    {
        CloseDevice((struct IORequest *)p->ispctl);
        p->ispopen = FALSE;
    }
    for (i = 0; i < PIPE_NRAW; i++)
    {
        buf_free(&p->raw[i]);
        if (p->rawisp[i])
            DeleteIORequest((struct IORequest *)p->rawisp[i]);
        p->rawisp[i] = NULL;
    }
    for (i = 0; i < PIPE_NCAP; i++)
        buf_free(&p->cap[i]);
    for (i = 0; i < PIPE_NMETA; i++)
        buf_free(&p->meta[i]);
    p->ready = NULL;
}

BOOL pipe_handle(struct Pipe *p)
{
    struct IOStdReq *io;
    BOOL fresh = FALSE;
    ULONG i;

    while ((io = (struct IOStdReq *)GetMsg(p->port)))
    {
        struct VideoBuffer *vb = io->io_Data;
        BOOL bad;

        p->outstanding--;
        for (i = 0; i < p->nraw; i++)
            if (io == p->rawisp[i])
                p->inisp--;
        if (!p->streaming || (io->io_Error == IOERR_ABORTED))
            continue;
        /* a failed buffer goes back where it came from, unless it keeps failing */
        bad = io->io_Error || (vb->flags & VIDEO_BUF_FLAG_ERROR) || !vb->bytesused;
        if (bad && (++p->errors > PIPE_MAX_ERRORS))
            continue;
        for (i = 0; i < p->nraw; i++)
        {
            if ((io == p->raw[i].io) && bad)
                queue(p, io, &p->raw[i].vb);
            else if (io == p->raw[i].io)
            {
                /* captured: on to the ISP */
                p->rawispvb[i] = p->raw[i].vb;
                p->rawispvb[i].type = VIDEO_BUF_TYPE_OUTPUT;
                queue(p, p->rawisp[i], &p->rawispvb[i]);
                p->inisp++;
            }
            else if (io == p->rawisp[i])
                queue(p, p->raw[i].io, &p->raw[i].vb);
        }
        for (i = 0; i < p->ncap; i++)
        {
            if ((io == p->cap[i].io) && bad)
                queue(p, io, &p->cap[i].vb);
            else if (io == p->cap[i].io)
            {
                p->errors = 0;
                if (p->ready)
                    queue(p, p->ready->io, &p->ready->vb);
                p->ready = &p->cap[i];
                p->frames++;
                fresh = TRUE;
            }
        }
        for (i = 0; i < PIPE_NMETA; i++)
        {
            if ((io == p->meta[i].io) && !bad)
            {
                camctrl_process(&p->ctrl, p->meta[i].vb.data, &p->co);
                apply(p);
            }
            if (io == p->meta[i].io)
                queue(p, io, &p->meta[i].vb);
        }
    }
    return fresh;
}

