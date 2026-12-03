/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    picamera.vhi: the Pi camera connector as a VHI driver. A stream
    process runs the camctrl pipeline (unicam.device through isp.device
    to RGB24) while pictures are asked for, and stops after 3 s without.
    Every picture is a frame taken after it was asked for.
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <devices/timer.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <vhi/vhi.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <string.h>

#include LC_LIBDEFS_FILE

#include "pipeline.h"

#define PC_DEFAULT_W    1280
#define PC_DEFAULT_H    720
#define PC_FULL_W       4608            /* the sensor's modes with the whole view */
#define PC_FULL_H       2592
#define PC_BINNED_W     2304
#define PC_BINNED_H     1296
#define PC_WARMUP       15              /* frames for exposure and colour to settle */
#define PC_IDLE         (3 * TICKS_PER_SECOND)
#define PC_TIMEOUT      (3 * TICKS_PER_SECOND)

struct DosLibrary *DOSBase;
static struct PiCamBase *pc_base;

static ULONG pc_ticks(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    return (ds.ds_Days * 24 * 60 + ds.ds_Minute) * 60 * TICKS_PER_SECOND + ds.ds_Tick;
}

/* The size a picture asked for w x h gets: 16:9 inside the box, even */
static void pc_size(ULONG *w, ULONG *h)
{
    ULONG bw = *w, bh = *h;

    if (!bw || !bh)
    {
        bw = PC_DEFAULT_W;
        bh = PC_DEFAULT_H;
    }
    if (bw > PC_FULL_W)
        bw = PC_FULL_W;
    if (bh > PC_FULL_H)
        bh = PC_FULL_H;
    if (bw * 9 > bh * 16)
        bw = bh * 16 / 9;
    else
        bh = bw * 9 / 16;
    /* the ISP's smallest height is 64 */
    if (bh < 72)
    {
        bw = 128;
        bh = 72;
    }
    *w = bw & ~1UL;
    *h = bh & ~1UL;
}

static void pc_reply(struct PCReq *r, BOOL ok)
{
    r->pr_OK = ok;
    ReplyMsg(&r->pr_Msg);
}

static void pc_copy(struct Pipe *pipe, struct PCReq *r)
{
    const UBYTE *src = pipe->ready->vb.data;
    UBYTE *dst = r->pr_RGB;
    ULONG y, rows = r->pr_Height, len = r->pr_Width * 3;

    if (rows > pipe->capfmt.height)
        rows = pipe->capfmt.height;
    if (len > pipe->capfmt.width * 3)
        len = pipe->capfmt.width * 3;
    for (y = 0; y < rows; y++, src += pipe->capfmt.bytesperline, dst += r->pr_Width * 3)
        CopyMem((APTR)src, dst, len);
}

/* The stream process. Started by pc_start(), with pb_Lock held there */
static void pc_stream(void)
{
    struct PiCamBase *PiCamBase = pc_base;
    struct PCReq *start = FindTask(NULL)->tc_UserData, *r, *next;
    struct MsgPort *port = NULL, *tport = NULL;
    struct timerequest *tr = NULL;
    struct Pipe *pipe = NULL;
    struct MinList waiting;
    ULONG w = 0, h = 0, warm = 0, last;
    BOOL ok = FALSE;

    NEWLIST((struct List *)&waiting);
    if ((port = CreateMsgPort()) && (tport = CreateMsgPort())
        && (tr = (struct timerequest *)CreateIORequest(tport, sizeof(*tr)))
        && !OpenDevice(TIMERNAME, UNIT_VBLANK, (struct IORequest *)tr, 0))
    {
        if ((pipe = AllocVec(sizeof(*pipe), MEMF_ANY | MEMF_CLEAR)))
            ok = pipe_open(pipe, TRUE, TRUE);
    }
    else if (tr)
        tr->tr_node.io_Device = NULL;
    if (ok)
        PiCamBase->pb_Port = port;
    pc_reply(start, ok);

    last = pc_ticks();
    if (ok)
    {
        tr->tr_node.io_Command = TR_ADDREQUEST;
        tr->tr_time.tv_secs = 0;
        tr->tr_time.tv_micro = 200000;
        SendIO((struct IORequest *)tr);
    }
    while (ok)
    {
        ULONG now;

        Wait((1UL << port->mp_SigBit) | (1UL << tport->mp_SigBit) | (1UL << pipe->port->mp_SigBit));
        now = pc_ticks();
        if (GetMsg(tport))
        {
            tr->tr_time.tv_secs = 0;
            tr->tr_time.tv_micro = 200000;
            SendIO((struct IORequest *)tr);
        }
        while ((r = (struct PCReq *)GetMsg(port)))
        {
            r->pr_Stamp = now;
            AddTail((struct List *)&waiting, (struct Node *)r);
            last = now;
        }

        /* the oldest request sets the size; a new size restarts the stream */
        r = (struct PCReq *)waiting.mlh_Head;
        if (r->pr_Msg.mn_Node.ln_Succ && (!pipe->streaming || (r->pr_Width != w) || (r->pr_Height != h)))
        {
            BOOL full;

            pipe_stop(pipe);
            w = r->pr_Width;
            h = r->pr_Height;
            full = (w > PC_BINNED_W) || (h > PC_BINNED_H);
            if (!pipe_start(pipe, full ? PC_FULL_W : PC_BINNED_W, full ? PC_FULL_H : PC_BINNED_H,
                            w, h, VIDEO_PIX_FMT_RGB24, FALSE))
            {
                D(bug("[picamera.vhi] %lux%lu would not start\n", (unsigned long)w, (unsigned long)h));
                ForeachNodeSafe(&waiting, r, next)
                {
                    Remove((struct Node *)r);
                    pc_reply(r, FALSE);
                }
                w = h = 0;
            }
            warm = pipe->frames + PC_WARMUP;
        }

        if (pipe->streaming && pipe_handle(pipe) && (pipe->frames > warm))
        {
            ForeachNodeSafe(&waiting, r, next)
            {
                if ((r->pr_Width == w) && (r->pr_Height == h))
                {
                    Remove((struct Node *)r);
                    pc_copy(pipe, r);
                    pc_reply(r, TRUE);
                }
            }
        }
        ForeachNodeSafe(&waiting, r, next)
        {
            if (now - r->pr_Stamp > PC_TIMEOUT)
            {
                Remove((struct Node *)r);
                pc_reply(r, FALSE);
            }
        }

        if (IsListEmpty((struct List *)&waiting) && (now - last > PC_IDLE))
            break;
    }

    /* no more requests: those sent meanwhile get none */
    if (ok)
    {
        ObtainSemaphore(&PiCamBase->pb_Lock);
        PiCamBase->pb_Port = NULL;
        while ((r = (struct PCReq *)GetMsg(port)))
            pc_reply(r, FALSE);
        ForeachNodeSafe(&waiting, r, next)
        {
            Remove((struct Node *)r);
            pc_reply(r, FALSE);
        }
        pipe_close(pipe);
        ReleaseSemaphore(&PiCamBase->pb_Lock);
        AbortIO((struct IORequest *)tr);
        WaitIO((struct IORequest *)tr);
    }
    else if (pipe)
        pipe_close(pipe);
    FreeVec(pipe);
    if (tr)
    {
        if (tr->tr_node.io_Device)
            CloseDevice((struct IORequest *)tr);
        DeleteIORequest((struct IORequest *)tr);
    }
    DeleteMsgPort(tport);
    DeleteMsgPort(port);

    /* the library stays until this code has returned */
    Forbid();
    PiCamBase->pb_Lib.lib_OpenCnt--;
}

/* The stream process, with pb_Lock held */
static BOOL pc_start(struct PiCamBase *PiCamBase)
{
    struct PCReq start;
    struct MsgPort *port;

    if (!(port = CreateMsgPort()))
        return FALSE;
    memset(&start, 0, sizeof(start));
    start.pr_Msg.mn_ReplyPort = port;
    start.pr_Msg.mn_Length = sizeof(start);
    PiCamBase->pb_Lib.lib_OpenCnt++;
    if (CreateNewProcTags(NP_Entry,     (IPTR)pc_stream,
                          NP_Name,      (IPTR)"picamera.vhi stream",
                          NP_Priority,  5,
                          NP_StackSize, 32768,
                          NP_UserData,  (IPTR)&start,
                          TAG_DONE))
    {
        WaitPort(port);
        GetMsg(port);
    }
    else
        PiCamBase->pb_Lib.lib_OpenCnt--;
    DeleteMsgPort(port);
    return start.pr_OK;
}

static BOOL pc_send(struct PiCamBase *PiCamBase, struct PCReq *r)
{
    BOOL ok = TRUE;

    ObtainSemaphore(&PiCamBase->pb_Lock);
    if (!PiCamBase->pb_Port)
        ok = pc_start(PiCamBase);
    if (ok)
        PutMsg(PiCamBase->pb_Port, &r->pr_Msg);
    ReleaseSemaphore(&PiCamBase->pb_Lock);
    return ok;
}

/* Is a camera on the connector? The sensor's model, once */
static BOOL pc_present(struct PiCamBase *PiCamBase)
{
    struct MsgPort *port;
    struct IOStdReq *io;
    BOOL found = FALSE;

    ObtainSemaphore(&PiCamBase->pb_Lock);
    if (PiCamBase->pb_Card[0] || PiCamBase->pb_Port)
        found = TRUE;
    else if ((port = CreateMsgPort()))
    {
        if ((io = (struct IOStdReq *)CreateIORequest(port, sizeof(*io))))
        {
            if (!OpenDevice("unicam.device", 0, (struct IORequest *)io, 0))
            {
                struct VideoCapability cap;

                memset(&cap, 0, sizeof(cap));
                io->io_Command = VCMD_QUERYCAP;
                io->io_Data = &cap;
                io->io_Length = sizeof(cap);
                DoIO((struct IORequest *)io);
                strcpy(PiCamBase->pb_Card, "Raspberry Pi Camera");
                if (cap.card[0])
                {
                    strcat(PiCamBase->pb_Card, " (");
                    strncat(PiCamBase->pb_Card, (char *)cap.card,
                            sizeof(PiCamBase->pb_Card) - strlen(PiCamBase->pb_Card) - 2);
                    strcat(PiCamBase->pb_Card, ")");
                }
                CloseDevice((struct IORequest *)io);
                found = TRUE;
            }
            DeleteIORequest((struct IORequest *)io);
        }
        DeleteMsgPort(port);
    }
    ReleaseSemaphore(&PiCamBase->pb_Lock);
    return found;
}

static struct vhi_image *pc_digitize(struct PiCamBase *PiCamBase, struct PCHandle *vh,
                                     struct vhi_digitize *dig, ULONG *err)
{
    struct vhi_image *img;
    struct MsgPort *port;
    struct PCReq r;
    ULONG w = dig ? dig->dim.dst_width : 0, h = dig ? dig->dim.dst_height : 0, bytes, i;
    UBYTE *pix;

    /* pictures are AllocVec()ed here and freed by the caller */
    if (dig && dig->custom_memhandling)
    {
        *err = VHI_ERR_UNKNOWN_OPTION;
        return NULL;
    }
    pc_size(&w, &h);
    bytes = w * h * 3;
    img = AllocVec(sizeof(*img), MEMF_PUBLIC | MEMF_CLEAR);
    pix = AllocVec(bytes, MEMF_PUBLIC);
    port = CreateMsgPort();
    if (!img || !pix || !port)
    {
        *err = VHI_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    memset(&r, 0, sizeof(r));
    r.pr_Msg.mn_ReplyPort = port;
    r.pr_Msg.mn_Length = sizeof(r);
    r.pr_Width = w;
    r.pr_Height = h;
    r.pr_RGB = pix;
    if (!pc_send(PiCamBase, &r))
    {
        *err = VHI_ERR_NO_HARDWARE;
        goto fail;
    }
    WaitPort(port);
    GetMsg(port);
    if (!r.pr_OK)
    {
        *err = VHI_ERR_NO_INPUT_DATA;
        goto fail;
    }
    DeleteMsgPort(port);
    if (vh->ph_ColorMode == VHI_MODE_GRAYSCALE)
        for (i = 0; i < bytes; i += 3)
            pix[i] = pix[i + 1] = pix[i + 2] = (30 * pix[i] + 59 * pix[i + 1] + 11 * pix[i + 2]) / 100;
    img->chunky = pix;
    img->width = w;
    img->height = h;
    img->type = VHI_RGB_24;
    img->scaled = TRUE;
    return img;

fail:
    DeleteMsgPort(port);
    FreeVec(pix);
    FreeVec(img);
    return NULL;
}

AROS_LH5(IPTR, vhi_api,
         AROS_LHA(ULONG, method, D2),
         AROS_LHA(ULONG, submethod, D3),
         AROS_LHA(APTR, attr, D4),
         AROS_LHA(ULONG *, errcode, D5),
         AROS_LHA(APTR, vhi_handle, D6),
         struct PiCamBase *, PiCamBase, 5, PiCam)
{
    AROS_LIBFUNC_INIT

    struct PCHandle *vh = vhi_handle;
    ULONG err = 0;
    IPTR result = 0;

    switch (method)
    {
    case VHI_METHOD_OPEN:
        if (!pc_present(PiCamBase))
            err = VHI_ERR_NO_HARDWARE;
        else if (!(vh = AllocVec(sizeof(*vh), MEMF_PUBLIC | MEMF_CLEAR)))
            err = VHI_ERR_OUT_OF_MEMORY;
        else
        {
            vh->ph_ColorMode = VHI_MODE_COLOR;
            result = (IPTR)vh;
        }
        break;

    case VHI_METHOD_CLOSE:
        FreeVec(vh);
        break;

    case VHI_METHOD_GET:
        switch (submethod)
        {
        case VHI_CARD_NAME:
            result = (IPTR)PiCamBase->pb_Card;
            break;
        case VHI_CARD_MANUFACTURER:
            result = (IPTR)"Raspberry Pi";
            break;
        case VHI_CARD_DRIVERAUTHOR:
            result = (IPTR)"AROS Development Team";
            break;
        case VHI_CARD_DRIVERVERSION:
            result = PiCamBase->pb_Lib.lib_Version;
            break;
        case VHI_CARD_DRIVERREVISION:
            result = PiCamBase->pb_Lib.lib_Revision;
            break;
        case VHI_NUMBER_OF_INPUTS:
            result = 1;
            break;
        case VHI_NAME_OF_INPUT:
            /* attr = input index; an AllocVec'd name the caller frees */
            if (attr)
                err = VHI_ERR_UNKNOWN_OPTION;
            else if ((result = (IPTR)AllocVec(sizeof(PiCamBase->pb_Card), MEMF_PUBLIC)))
                CopyMem(PiCamBase->pb_Card, (APTR)result, sizeof(PiCamBase->pb_Card));
            else
                err = VHI_ERR_OUT_OF_MEMORY;
            break;
        case VHI_SUPPORTED_MODES:
            result = VHI_MODE_COLOR | VHI_MODE_GRAYSCALE;
            break;
        case VHI_SUPPORTED_VIDEOFORMATS:
            result = VHI_FORMAT_NOVIDEO;
            break;
        case VHI_SUPPORTED_OPTIONS:
            result = 0;
            break;
        case VHI_COLOR_MODE:
            if (vh)
                result = vh->ph_ColorMode;
            else
                err = VHI_ERR_INTERNAL_ERROR;
            break;
        case VHI_MAXIMUM_SIZE:
            if (attr)
            {
                struct vhi_size *sz = attr;

                sz->max_width = PC_FULL_W;
                sz->max_height = PC_FULL_H;
                sz->fixed = FALSE;
                sz->scalable = TRUE;
            }
            break;
        default:
            err = VHI_ERR_UNKNOWN_METHOD;
            break;
        }
        break;

    case VHI_METHOD_SET:
        if (!vh)
        {
            err = VHI_ERR_INTERNAL_ERROR;
            break;
        }
        switch (submethod)
        {
        case VHI_OPTIONS:
        {
            struct vhi_setoptions *so = attr;

            if (so && ((so->option != VHI_OPT_INPUT) || so->value))
                err = VHI_ERR_UNKNOWN_OPTION;
            break;
        }
        case VHI_COLOR_MODE:
            if (((IPTR)attr == VHI_MODE_COLOR) || ((IPTR)attr == VHI_MODE_GRAYSCALE))
                vh->ph_ColorMode = (ULONG)(IPTR)attr;
            else
                err = VHI_ERR_UNKNOWN_OPTION;
            break;
        case VHI_VIDEOFORMAT:
            if ((IPTR)attr != VHI_FORMAT_NOVIDEO)
                err = VHI_ERR_UNKNOWN_OPTION;
            break;
        default:
            err = VHI_ERR_UNKNOWN_OPTION;
            break;
        }
        break;

    case VHI_METHOD_PERFORM:
        if (!vh)
        {
            err = VHI_ERR_INTERNAL_ERROR;
            break;
        }
        switch (submethod)
        {
        case VHI_CHECK_DIGITIZE_SIZE:
            if (attr)
            {
                struct vhi_dimensions *dim = attr;

                pc_size(&dim->dst_width, &dim->dst_height);
                dim->x1 = dim->y1 = 0;
                dim->x2 = PC_FULL_W;
                dim->y2 = PC_FULL_H;
            }
            else
                err = VHI_ERR_UNKNOWN_OPTION;
            break;
        case VHI_DIGITIZE_PICTURE:
            result = (IPTR)pc_digitize(PiCamBase, vh, attr, &err);
            break;
        default:
            err = VHI_ERR_UNKNOWN_METHOD;
            break;
        }
        break;

    default:
        err = VHI_ERR_UNKNOWN_METHOD;
        break;
    }

    if (errcode)
        *errcode = err;
    return result;

    AROS_LIBFUNC_EXIT
}

static int GM_UNIQUENAME(Init)(struct PiCamBase *PiCamBase)
{
    InitSemaphore(&PiCamBase->pb_Lock);
    pc_base = PiCamBase;
    return (DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 36)) != NULL;
}

static int GM_UNIQUENAME(Expunge)(struct PiCamBase *PiCamBase)
{
    CloseLibrary((struct Library *)DOSBase);
    return TRUE;
}

ADD2INITLIB(GM_UNIQUENAME(Init), 0)
ADD2EXPUNGELIB(GM_UNIQUENAME(Expunge), 0)
