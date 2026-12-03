/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    isp.device: the VideoCore ISP (ril.isp) as a <hardware/bcm2708_video.h>
    memory-to-memory device, from the clean-room bcm2835-isp-spec.md.

    OUTPUT takes packed 10-bit Bayer frames, CAPTURE returns them as
    planar YUV 4:2:0 (rows of bytesperline, the height rounded up to 16
    for the plane offsets) or packed RGB24, META_CAPTURE returns the frame's statistics
    (struct bcm2835_isp_stats). The ISP parameters are controls, set on
    the input port; the firmware applies them at the next frame.

    Buffers go to the VideoCore by VCHIQ bulk transfer, not zero-copy.
    The lens shading table, which the firmware holds by handle, is copied
    into VideoCore memory from the firmware's mailbox allocator.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <hardware/bcm2835isp.h>
#include <exec/errors.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/mbox.h>

#include <string.h>

#include LC_LIBDEFS_FILE

struct DosLibrary *DOSBase;
APTR KernelBase, MBoxBase;

static IPTR periiobase;
#define ARM_PERIIOBASE periiobase
#include <hardware/bcm2708.h>
#include <hardware/videocore.h>

#define ALIGN(x, a)     (((x) + (a) - 1) & ~((a) - 1))
#define MAX(a, b)       (((a) > (b)) ? (a) : (b))
#define CLAMP(v, l, h)  (((v) < (l)) ? (l) : ((v) > (h)) ? (h) : (v))

#define ISP_MAX_BUFFERS 16
#define ISP_IDLE_TICKS  (2 * TICKS_PER_SECOND)

/* Camera group parameters (userland mmal_parameters_camera.h) */
#define PARAM_CUSTOM_AWB_GAINS  0x10044
#define PARAM_BLACK_LEVEL       0x10053
#define PARAM_CUSTOM_CCM        0x10058
#define PARAM_DIGITAL_GAIN      0x1005A
#define PARAM_DENOISE           0x1005B
#define PARAM_SHARPEN           0x1005C
#define PARAM_GREEN_EQ          0x1005D
#define PARAM_DPC               0x1005E
#define PARAM_GAMMA             0x1005F
#define PARAM_CDN               0x10060
#define PARAM_LENS_SHADING      0x10052

/* 63 x 48 cells, corner sampled, four channels */
#define LS_MAX_BYTES            (64 * 49 * 4 * sizeof(UWORD))
#define MEM_FLAG_L1_NONALLOCATING 0x0C

#define COLOR_SPACE_JPEG_JFIF   MMAL_FOURCC('Y','J','F','I')

static const ULONG bayer10p[] =
{
    VIDEO_PIX_FMT_SBGGR10P, VIDEO_PIX_FMT_SGBRG10P, VIDEO_PIX_FMT_SGRBG10P, VIDEO_PIX_FMT_SRGGB10P
};

/* The compound controls and their firmware parameters */
static const struct { ULONG cid, param, size; } ext_ctrls[] =
{
    { VIDEO_CID_BCM2835_ISP_CC_MATRIX,  PARAM_CUSTOM_CCM,  sizeof(struct bcm2835_isp_custom_ccm) },
    { VIDEO_CID_BCM2835_ISP_BLACK_LEVEL, PARAM_BLACK_LEVEL, sizeof(struct bcm2835_isp_black_level) },
    { VIDEO_CID_BCM2835_ISP_GEQ,        PARAM_GREEN_EQ,    sizeof(struct bcm2835_isp_geq) },
    { VIDEO_CID_BCM2835_ISP_GAMMA,      PARAM_GAMMA,       sizeof(struct bcm2835_isp_gamma) },
    { VIDEO_CID_BCM2835_ISP_DENOISE,    PARAM_DENOISE,     sizeof(struct bcm2835_isp_denoise) },
    { VIDEO_CID_BCM2835_ISP_SHARPEN,    PARAM_SHARPEN,     sizeof(struct bcm2835_isp_sharpen) },
    { VIDEO_CID_BCM2835_ISP_DPC,        PARAM_DPC,         sizeof(struct bcm2835_isp_dpc) },
    { VIDEO_CID_BCM2835_ISP_CDN,        PARAM_CDN,         sizeof(struct bcm2835_isp_cdn) },
};

static LONG queue_of(ULONG type)
{
    switch (type)
    {
    case VIDEO_BUF_TYPE_OUTPUT:         return Q_OUT;
    case VIDEO_BUF_TYPE_CAPTURE:        return Q_CAP;
    case VIDEO_BUF_TYPE_META_CAPTURE:   return Q_META;
    }
    return -1;
}

static struct VCMMALPort *port_of(struct ISPUnit *u, ULONG q)
{
    return (q == Q_OUT) ? &u->comp->input[0] : &u->comp->output[(q == Q_CAP) ? 0 : 2];
}

/* Fill in the derived fields of a queue's format */
static void fmt_fix(struct ISPUnit *u, ULONG q, struct VideoFormat *f)
{
    ULONG i;

    f->field = VIDEO_FIELD_NONE;
    if (q == Q_META)
    {
        f->width = f->height = f->bytesperline = 0;
        f->pixelformat = VIDEO_META_FMT_BCM2835_ISP_STATS;
        f->sizeimage = MAX(sizeof(struct bcm2835_isp_stats), u->comp->output[2].port.buffer_size_recommended);
        return;
    }
    f->width = CLAMP(f->width, 64, 16384) & ~1UL;
    f->height = CLAMP(f->height, 64, 16384) & ~1UL;
    if (q == Q_OUT)
    {
        for (i = 0; (i < 4) && (bayer10p[i] != f->pixelformat); i++)
            ;
        if (i == 4)
            f->pixelformat = VIDEO_PIX_FMT_SBGGR10P;
        f->bytesperline = ALIGN(f->width * 5 / 4, 32);
        f->sizeimage = f->bytesperline * f->height;
    }
    else if (f->pixelformat == VIDEO_PIX_FMT_RGB24)
    {
        /* the firmware aligns 24-bit RGB to 32 pixels; sRGB */
        f->bytesperline = ALIGN(f->width, 32) * 3;
        f->sizeimage = f->bytesperline * ALIGN(f->height, 16);
        f->colorspace = VIDEO_COLORSPACE_DEFAULT;
    }
    else
    {
        f->pixelformat = VIDEO_PIX_FMT_YUV420;
        f->bytesperline = ALIGN(f->width, 64);
        f->sizeimage = f->bytesperline * ALIGN(f->height, 16) * 3 / 2;
        f->colorspace = VIDEO_COLORSPACE_JPEG;
    }
}

/*
 * Replies and the vcmmal callbacks (on its worker task)
 */
static void reply_buf(struct ISPBuf *ib, BYTE err)
{
    ib->io->io_Error = err;
    ReplyMsg(&ib->io->io_Message);
    FreeVec(ib);
}

static void abort_list(struct MinList *list)
{
    struct ISPBuf *ib;

    while ((ib = (struct ISPBuf *)RemHead((struct List *)list)))
        reply_buf(ib, IOERR_ABORTED);
}

static void send_waiting(struct ISPUnit *u, ULONG q);

static void buffer_cb(struct VCMMALPort *port, struct VCMMALBuffer *buf)
{
    struct ISPUnit *u = port->user_data;
    struct ISPBuf *ib = buf->user_data;
    struct VideoBuffer *vb = ib->vb;
    ULONG q = ib->q;

    ObtainSemaphore(&u->lock);
    Remove((struct Node *)ib);
    if (ib->lost)
    {
        FreeVec(ib);
        ReleaseSemaphore(&u->lock);
        return;
    }
    u->busy[q]--;
    if (u->aborting[q] || !u->streaming[q])
        reply_buf(ib, IOERR_ABORTED);
    else
    {
        if (q != Q_OUT)
        {
            if (buf->length && buf->offset)
                memmove(buf->data, buf->data + buf->offset, buf->length);
            vb->bytesused = buf->length;
            vb->timestamp = (buf->pts != MMAL_TIME_UNKNOWN) ? (UQUAD)buf->pts : 0;
            vb->field = VIDEO_FIELD_NONE;
            vb->flags = (buf->flags & (MMAL_BUFFER_HEADER_FLAG_CORRUPTED | MMAL_BUFFER_HEADER_FLAG_TRANSMISSION_FAILED))
                        ? VIDEO_BUF_FLAG_ERROR : 0;
        }
        vb->sequence = u->sequence[q]++;
        reply_buf(ib, 0);
        send_waiting(u, q);
    }
    ReleaseSemaphore(&u->lock);
}

static void event_cb(struct VCMMALPort *port, ULONG cmd, const UBYTE *data, ULONG length)
{
    if (cmd == MMAL_EVENT_ERROR)
        bug("[ISP] VideoCore error %d on port %u:%u\n",
            (length >= 4) ? (int)*(const ULONG *)data : -1,
            (unsigned)port->type, (unsigned)port->index);
}

/* To the VideoCore; called with u->lock held */
static void send_buf(struct ISPUnit *u, struct ISPBuf *ib)
{
    struct VideoBuffer *vb = ib->vb;

    ib->b.data = vb->data;
    ib->b.alloc_size = vb->length;
    ib->b.offset = 0;
    if (ib->q == Q_OUT)
    {
        /* one frame per buffer */
        ib->b.length = vb->bytesused ? vb->bytesused : u->fmt[Q_OUT].sizeimage;
        ib->b.flags = MMAL_BUFFER_HEADER_FLAG_FRAME_END;
        ib->b.pts = vb->timestamp;
        ib->b.dts = MMAL_TIME_UNKNOWN;
    }
    else
        ib->b.length = ib->b.flags = 0;
    u->busy[ib->q]++;
    AddTail((struct List *)&u->sent[ib->q], (struct Node *)&ib->node);
    if (VCMMAL_SendBuffer(port_of(u, ib->q), &ib->b) != MMAL_SUCCESS)
    {
        Remove((struct Node *)ib);
        u->busy[ib->q]--;
        reply_buf(ib, VIDEOERR_IO);
    }
}

/* No more at a time than the port has buffers for; called with u->lock held */
static void send_waiting(struct ISPUnit *u, ULONG q)
{
    struct ISPBuf *ib;

    while ((u->busy[q] < port_of(u, q)->port.buffer_num)
           && (ib = (struct ISPBuf *)RemHead((struct List *)&u->wait[q])))
        send_buf(u, ib);
}

/* Until the VideoCore has returned every buffer of a queue */
static void wait_idle(struct ISPUnit *u, ULONG q)
{
    struct ISPBuf *ib;
    ULONG ticks, n;

    for (ticks = 0; ticks < ISP_IDLE_TICKS; ticks++)
    {
        ObtainSemaphore(&u->lock);
        n = u->busy[q];
        ReleaseSemaphore(&u->lock);
        if (!n)
            return;
        Delay(1);
    }
    bug("[ISP] %u buffers of queue %u not returned\n", (unsigned)u->busy[q], (unsigned)q);

    /* Reply them anyway; the VideoCore's copies go on close */
    ObtainSemaphore(&u->lock);
    while ((ib = (struct ISPBuf *)RemHead((struct List *)&u->sent[q])))
    {
        ib->io->io_Error = IOERR_ABORTED;
        ReplyMsg(&ib->io->io_Message);
        ib->lost = TRUE;
        AddTail((struct List *)&u->lost, (struct Node *)&ib->node);
    }
    u->busy[q] = 0;
    ReleaseSemaphore(&u->lock);
}

/*
 * Commands
 */
static BYTE cmd_querycap(struct IOStdReq *io)
{
    struct VideoCapability *cap = io->io_Data;

    memset(cap, 0, sizeof(*cap));
    strcpy(cap->driver, "isp");
    strcpy(cap->card, "VideoCore ISP");
    cap->version = 1;
    cap->capabilities = VIDEO_CAP_VIDEO_M2M | VIDEO_CAP_STREAMING;
    return 0;
}

static BYTE cmd_enum_fmt(struct IOStdReq *io)
{
    struct VideoFmtDesc *d = io->io_Data;
    LONG q = queue_of(d->type);

    d->flags = 0;
    if ((q == Q_OUT) && (d->index < 4))
    {
        d->pixelformat = bayer10p[d->index];
        strcpy(d->description, "10-bit Bayer, CSI-2 packed");
        return 0;
    }
    if ((q == Q_CAP) && !d->index)
    {
        d->pixelformat = VIDEO_PIX_FMT_YUV420;
        strcpy(d->description, "Planar YUV 4:2:0");
        return 0;
    }
    if ((q == Q_CAP) && (d->index == 1))
    {
        d->pixelformat = VIDEO_PIX_FMT_RGB24;
        strcpy(d->description, "24-bit RGB");
        return 0;
    }
    if ((q == Q_META) && !d->index)
    {
        d->pixelformat = VIDEO_META_FMT_BCM2835_ISP_STATS;
        strcpy(d->description, "ISP statistics");
        return 0;
    }
    return VIDEOERR_INVAL;
}

static BYTE cmd_fmt(struct ISPUnit *u, struct IOStdReq *io)
{
    struct VideoFormat *f = io->io_Data;
    LONG q = queue_of(f->type);

    if (q < 0)
        return VIDEOERR_INVAL;
    if (io->io_Command == VCMD_G_FMT)
    {
        *f = u->fmt[q];
        return 0;
    }
    fmt_fix(u, q, f);
    if (io->io_Command == VCMD_S_FMT)
    {
        /* queued buffers were checked against the old size */
        if (u->streaming[q] || !IsListEmpty((struct List *)&u->wait[q]))
            return VIDEOERR_BUSY;
        u->fmt[q] = *f;
    }
    return 0;
}

static BYTE cmd_reqbufs(struct ISPUnit *u, struct IOStdReq *io)
{
    struct VideoRequestBuffers *r = io->io_Data;
    LONG q = queue_of(r->type);

    if (q < 0)
        return VIDEOERR_INVAL;
    r->count = CLAMP(r->count, 1, ISP_MAX_BUFFERS);
    u->count[q] = r->count;
    return 0;
}

static BOOL cmd_qbuf(struct ISPUnit *u, struct IOStdReq *io)
{
    struct VideoBuffer *vb = io->io_Data;
    LONG q = queue_of(vb->type);
    struct ISPBuf *ib;

    io->io_Error = VIDEOERR_INVAL;
    if ((q < 0) || !vb->data || (vb->length < u->fmt[q].sizeimage))
        return FALSE;
    io->io_Error = VIDEOERR_NOMEM;
    if (!(ib = AllocVec(sizeof(*ib), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    ib->io = io;
    ib->vb = vb;
    ib->q = q;
    ib->b.user_data = ib;
    io->io_Flags &= ~IOF_QUICK;
    io->io_Error = 0;

    ObtainSemaphore(&u->lock);
    AddTail((struct List *)&u->wait[q], (struct Node *)&ib->node);
    if (u->streaming[q])
        send_waiting(u, q);
    ReleaseSemaphore(&u->lock);
    return TRUE;
}

/* A queue's format and buffers to its port */
static BOOL commit(struct ISPUnit *u, ULONG q)
{
    struct VCMMALPort *p = port_of(u, q);
    struct VideoFormat *f = &u->fmt[q];

    if (q != Q_META)
    {
        BOOL rgb = f->pixelformat == VIDEO_PIX_FMT_RGB24;

        p->format.type = MMAL_ES_TYPE_VIDEO;
        p->format.encoding = (q == Q_OUT) ? f->pixelformat : rgb ? MMAL_ENCODING_RGB24 : MMAL_ENCODING_I420;
        /* the stride, as the firmware takes it: a width in pixels */
        p->es.video.width = (q == Q_OUT) ? f->bytesperline * 8 / 10 : rgb ? f->bytesperline / 3 : f->bytesperline;
        p->es.video.height = (q == Q_OUT) ? f->height : ALIGN(f->height, 16);
        p->es.video.crop.x = p->es.video.crop.y = 0;
        p->es.video.crop.width = f->width;
        p->es.video.crop.height = f->height;
        p->es.video.color_space = ((q == Q_OUT) || rgb) ? MMAL_COLOR_SPACE_UNKNOWN : COLOR_SPACE_JPEG_JFIF;
    }
    p->port.buffer_num = MAX(u->count[q], p->port.buffer_num_min);
    p->port.buffer_size = MAX(f->sizeimage, p->port.buffer_size_min);
    if (VCMMAL_PortFormatCommit(p) != MMAL_SUCCESS)
    {
        bug("[ISP] format of queue %u refused\n", (unsigned)q);
        return FALSE;
    }
    return TRUE;
}

/* The port on; the component first time round */
static BYTE cmd_streamon(struct ISPUnit *u, ULONG type)
{
    LONG q = queue_of(type);
    struct VCMMALPort *p;
    BOOL lost;
    ULONG i;

    if (q < 0)
        return VIDEOERR_INVAL;
    if (u->streaming[q])
        return 0;
    /* lost buffers: the VideoCore's ports cannot be trusted until a new open */
    ObtainSemaphore(&u->lock);
    lost = !IsListEmpty((struct List *)&u->lost);
    ReleaseSemaphore(&u->lock);
    if (lost)
        return VIDEOERR_IO;
    p = port_of(u, q);
    if (!commit(u, q))
        return VIDEOERR_INVAL;
    if (!u->enabled)
    {
        /* every port configured before the component starts, or the first frame fails */
        for (i = 0; i < NUM_QUEUES; i++)
            if ((i != q) && !commit(u, i))
                return VIDEOERR_INVAL;
        if ((VCMMAL_PortEnable(&u->comp->control, NULL) != MMAL_SUCCESS)
            || (VCMMAL_ComponentEnable(u->comp) != MMAL_SUCCESS))
            return VIDEOERR_IO;
        u->enabled = TRUE;
    }
    if (VCMMAL_PortEnable(p, buffer_cb) != MMAL_SUCCESS)
        return VIDEOERR_IO;

    ObtainSemaphore(&u->lock);
    u->streaming[q] = TRUE;
    u->sequence[q] = 0;
    send_waiting(u, q);
    ReleaseSemaphore(&u->lock);
    return 0;
}

/* The firmware returns the port's buffers when it is disabled */
static BYTE cmd_streamoff(struct ISPUnit *u, ULONG type)
{
    LONG q = queue_of(type);
    struct ISPBuf *ib;

    if (q < 0)
        return VIDEOERR_INVAL;
    if (u->streaming[q])
    {
        ObtainSemaphore(&u->lock);
        u->aborting[q] = TRUE;
        /* vcmmal drops what does not fit: nothing more into client memory */
        ForeachNode(&u->sent[q], ib)
            ib->b.alloc_size = 0;
        ReleaseSemaphore(&u->lock);
        VCMMAL_PortDisable(port_of(u, q));
        wait_idle(u, q);
        ObtainSemaphore(&u->lock);
        u->streaming[q] = FALSE;
        u->aborting[q] = FALSE;
        ReleaseSemaphore(&u->lock);
    }
    ObtainSemaphore(&u->lock);
    abort_list(&u->wait[q]);
    ReleaseSemaphore(&u->lock);
    return 0;
}

static BYTE set_awb(struct ISPUnit *u)
{
    MMAL_RATIONAL_T g[2] = { { u->rgain, 1000 }, { u->bgain, 1000 } };

    return VCMMAL_PortParameterSet(&u->comp->input[0], PARAM_CUSTOM_AWB_GAINS, g, sizeof(g))
           ? VIDEOERR_IO : 0;
}

/* Gains x1000 */
static BYTE cmd_ctrl(struct ISPUnit *u, struct IOStdReq *io)
{
    struct VideoControl *c = io->io_Data;
    LONG *v;

    switch (c->id)
    {
    case VIDEO_CID_RED_BALANCE:     v = &u->rgain; break;
    case VIDEO_CID_BLUE_BALANCE:    v = &u->bgain; break;
    case VIDEO_CID_DIGITAL_GAIN:    v = &u->dgain; break;
    default:                        return VIDEOERR_INVAL;
    }
    if (io->io_Command == VCMD_G_CTRL)
    {
        c->value = *v;
        return 0;
    }
    *v = CLAMP(c->value, 1, 65535);
    if (c->id == VIDEO_CID_DIGITAL_GAIN)
    {
        MMAL_RATIONAL_T g = { u->dgain, 1000 };

        return VCMMAL_PortParameterSet(&u->comp->input[0], PARAM_DIGITAL_GAIN, &g, sizeof(g))
               ? VIDEOERR_IO : 0;
    }
    return set_awb(u);
}

/* A firmware property tag: nin values in, nout back in v */
static BOOL vc_prop(ULONG tag, ULONG *v, ULONG nin, ULONG nout)
{
    /* where the VideoCore can see it */
    UBYTE *raw = AllocMem(64 + 63, MEMF_31BIT);
    volatile ULONG *m = (volatile ULONG *)ALIGN((IPTR)raw, 64);
    ULONG n = MAX(nin, nout), i;
    BOOL ok;

    if (!raw)
        return FALSE;

    m[0] = AROS_LONG2LE((6 + n) * 4);
    m[1] = AROS_LONG2LE(VCTAG_REQ);
    m[2] = AROS_LONG2LE(tag);
    m[3] = AROS_LONG2LE(n * 4);
    m[4] = AROS_LONG2LE(nin * 4);
    for (i = 0; i < n; i++)
        m[5 + i] = AROS_LONG2LE((i < nin) ? v[i] : 0);
    m[5 + n] = 0;
    ok = (MBoxCall((void *)VCMB_BASE, VCMB_PROPCHAN, (APTR)m) == m) && (AROS_LE2LONG(m[1]) == VCTAG_RESP);
    for (i = 0; ok && (i < nout); i++)
        v[i] = AROS_LE2LONG(m[5 + i]);
    FreeMem(raw, 64 + 63);
    return ok;
}

static void ls_free(struct ISPUnit *u)
{
    ULONG v[1] = { u->ls_handle };

    vc_prop(VCTAG_UNLOCKMEM, v, 1, 1);
    v[0] = u->ls_handle;
    vc_prop(VCTAG_FREEMEM, v, 1, 1);
    u->ls_handle = 0;
    u->ls_table = NULL;
}

/* MMAL_PARAMETER_LENS_SHADING_V2_T; off still needs a valid cell size */
static BYTE ls_param(struct ISPUnit *u, const struct bcm2835_isp_lens_shading *ls)
{
    ULONG p[9] = { 0, 16, 0, 0, 0, 0, 0, 0, 0 };

    if (ls)
    {
        p[0] = 1;
        p[1] = ls->grid_cell_size;
        p[2] = ls->grid_width;
        p[3] = ls->grid_stride;
        p[4] = ls->grid_height;
        p[5] = u->ls_handle;
        p[6] = ls->ref_transform;
        p[7] = ls->corner_sampled;
        p[8] = ls->gain_format;
    }
    return VCMMAL_PortParameterSet(&u->comp->input[0], PARAM_LENS_SHADING, p, sizeof(p))
           ? VIDEOERR_IO : 0;
}

static BYTE set_lens_shading(struct ISPUnit *u, const struct bcm2835_isp_lens_shading *ls)
{
    ULONG n, i, v[3];

    if (!ls->enabled)
        return ls_param(u, NULL);
    if (!ls->table || !ls->grid_width || (ls->grid_width > ls->grid_stride) || (ls->grid_stride > 64)
        || !ls->grid_height || (ls->grid_height > 49))
        return VIDEOERR_INVAL;
    n = ls->grid_stride * ls->grid_height * 4;
    if (!u->ls_handle)
    {
        v[0] = LS_MAX_BYTES;
        v[1] = 4096;
        v[2] = MEM_FLAG_L1_NONALLOCATING;
        if (!vc_prop(VCTAG_ALLOCMEM, v, 3, 1) || !v[0])
            return VIDEOERR_NOMEM;
        u->ls_handle = v[0];
        if (!vc_prop(VCTAG_LOCKMEM, v, 1, 1) || !v[0])
        {
            ls_free(u);
            return VIDEOERR_NOMEM;
        }
        /* mapped as Device memory: aligned stores only */
        u->ls_table = (volatile UWORD *)(IPTR)(v[0] & 0x3fffffff);
    }
    for (i = 0; i < n; i++)
        u->ls_table[i] = ls->table[i];
    __sync_synchronize();
    return ls_param(u, ls);
}

static BYTE cmd_ext_ctrl(struct ISPUnit *u, struct IOStdReq *io)
{
    struct VideoExtControl *c = io->io_Data;
    ULONG i;

    if (c->id == VIDEO_CID_BCM2835_ISP_LENS_SHADING)
    {
        if (!c->data || (c->size < sizeof(struct bcm2835_isp_lens_shading)))
            return VIDEOERR_INVAL;
        return set_lens_shading(u, c->data);
    }
    for (i = 0; i < sizeof(ext_ctrls) / sizeof(ext_ctrls[0]); i++)
    {
        if (ext_ctrls[i].cid != c->id)
            continue;
        if (!c->data || (c->size < ext_ctrls[i].size))
            return VIDEOERR_INVAL;
        return VCMMAL_PortParameterSet(&u->comp->input[0], ext_ctrls[i].param, c->data, ext_ctrls[i].size)
               ? VIDEOERR_IO : 0;
    }
    return VIDEOERR_INVAL;
}

static const UBYTE io_sizes[] =
{
    [VCMD_QUERYCAP - CMD_NONSTD]    = sizeof(struct VideoCapability),
    [VCMD_ENUM_FMT - CMD_NONSTD]    = sizeof(struct VideoFmtDesc),
    [VCMD_G_FMT - CMD_NONSTD]       = sizeof(struct VideoFormat),
    [VCMD_S_FMT - CMD_NONSTD]       = sizeof(struct VideoFormat),
    [VCMD_TRY_FMT - CMD_NONSTD]     = sizeof(struct VideoFormat),
    [VCMD_REQBUFS - CMD_NONSTD]     = sizeof(struct VideoRequestBuffers),
    [VCMD_QBUF - CMD_NONSTD]        = sizeof(struct VideoBuffer),
    [VCMD_STREAMON - CMD_NONSTD]    = 0,
    [VCMD_STREAMOFF - CMD_NONSTD]   = 0,
    [VCMD_G_CTRL - CMD_NONSTD]      = sizeof(struct VideoControl),
    [VCMD_S_CTRL - CMD_NONSTD]      = sizeof(struct VideoControl),
    [VCMD_S_EXT_CTRL - CMD_NONSTD]  = sizeof(struct VideoExtControl),
};

AROS_LH1(void, BeginIO,
         AROS_LHA(struct IOStdReq *, io, A1),
         struct ISPBase *, ISPBase, 5, ISP)
{
    AROS_LIBFUNC_INIT

    struct ISPUnit *u = (struct ISPUnit *)io->io_Unit;
    ULONG c = io->io_Command - CMD_NONSTD;
    BOOL queued = FALSE;
    BYTE err = 0;

    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;

    if (io->io_Command < CMD_NONSTD || c >= sizeof(io_sizes) / sizeof(io_sizes[0]))
    {
        err = IOERR_NOCMD;
        goto done;
    }
    if (io_sizes[c] && (!io->io_Data || io->io_Length < io_sizes[c]))
    {
        err = VIDEOERR_INVAL;
        goto done;
    }

    ObtainSemaphore(&u->op_lock);
    switch (io->io_Command)
    {
    case VCMD_QUERYCAP:     err = cmd_querycap(io); break;
    case VCMD_ENUM_FMT:     err = cmd_enum_fmt(io); break;
    case VCMD_G_FMT:
    case VCMD_S_FMT:
    case VCMD_TRY_FMT:      err = cmd_fmt(u, io); break;
    case VCMD_REQBUFS:      err = cmd_reqbufs(u, io); break;
    case VCMD_QBUF:
        queued = cmd_qbuf(u, io);
        err = io->io_Error;
        break;
    case VCMD_STREAMON:     err = cmd_streamon(u, io->io_Length); break;
    case VCMD_STREAMOFF:    err = cmd_streamoff(u, io->io_Length); break;
    case VCMD_G_CTRL:
    case VCMD_S_CTRL:       err = cmd_ctrl(u, io); break;
    case VCMD_S_EXT_CTRL:   err = cmd_ext_ctrl(u, io); break;
    default:                err = IOERR_NOCMD; break;
    }
    ReleaseSemaphore(&u->op_lock);

    if (queued)
        return;

done:
    io->io_Error = err;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);

    AROS_LIBFUNC_EXIT
}

/* Only requests the VideoCore does not hold can be taken back */
AROS_LH1(LONG, AbortIO,
         AROS_LHA(struct IORequest *, io, A1),
         struct ISPBase *, ISPBase, 6, ISP)
{
    AROS_LIBFUNC_INIT

    struct ISPUnit *u = (struct ISPUnit *)io->io_Unit;
    struct ISPBuf *ib;
    ULONG q;

    ObtainSemaphore(&u->lock);
    for (q = 0; q < NUM_QUEUES; q++)
    {
        ForeachNode(&u->wait[q], ib)
        {
            if ((struct IORequest *)ib->io == io)
            {
                Remove((struct Node *)ib);
                reply_buf(ib, IOERR_ABORTED);
                ReleaseSemaphore(&u->lock);
                return 0;
            }
        }
    }
    ReleaseSemaphore(&u->lock);
    return 0;

    AROS_LIBFUNC_EXIT
}

static int GM_UNIQUENAME(Init)(struct ISPBase *ISPBase)
{
    KernelBase = OpenResource("kernel.resource");
    MBoxBase = OpenResource("mbox.resource");
    if (!KernelBase || !MBoxBase)
        return FALSE;
    periiobase = KrnGetSystemAttr(KATTR_PeripheralBase);
    DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 36);
    return DOSBase != NULL;
}

static int GM_UNIQUENAME(Expunge)(struct ISPBase *ISPBase)
{
    CloseLibrary((struct Library *)DOSBase);
    return TRUE;
}

static int GM_UNIQUENAME(Open)(struct ISPBase *ISPBase, struct IOStdReq *io, ULONG unitnum, ULONG flags)
{
    struct ISPUnit *u;
    ULONG q;

    if (unitnum != 0)
        return FALSE;
    if (!(u = AllocVec(sizeof(*u), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    InitSemaphore(&u->op_lock);
    InitSemaphore(&u->lock);
    for (q = 0; q < NUM_QUEUES; q++)
    {
        NEWLIST((struct List *)&u->wait[q]);
        NEWLIST((struct List *)&u->sent[q]);
        u->count[q] = 2;
    }
    NEWLIST((struct List *)&u->lost);
    u->rgain = u->bgain = u->dgain = 1000;

    if (!(u->mmal = VCMMAL_Open()))
    {
        FreeVec(u);
        return FALSE;
    }
    if ((VCMMAL_ComponentCreate(u->mmal, "ril.isp", &u->comp) != MMAL_SUCCESS)
        || (u->comp->input_num < 1) || (u->comp->output_num < 3))
    {
        if (u->comp)
            VCMMAL_ComponentDestroy(u->comp);
        VCMMAL_Close(u->mmal);
        FreeVec(u);
        return FALSE;
    }
    u->comp->user_data = u;
    u->comp->event_cb = event_cb;
    u->comp->control.user_data = u;
    u->comp->input[0].user_data = u;
    u->comp->output[0].user_data = u;
    u->comp->output[2].user_data = u;

    /* 2304x1296 BGGR in and out until set */
    u->fmt[Q_OUT].type = VIDEO_BUF_TYPE_OUTPUT;
    u->fmt[Q_CAP].type = VIDEO_BUF_TYPE_CAPTURE;
    u->fmt[Q_META].type = VIDEO_BUF_TYPE_META_CAPTURE;
    for (q = 0; q < NUM_QUEUES; q++)
    {
        u->fmt[q].width = 2304;
        u->fmt[q].height = 1296;
        fmt_fix(u, q, &u->fmt[q]);
    }

    io->io_Unit = (struct Unit *)u;
    return TRUE;
}

static int GM_UNIQUENAME(Close)(struct ISPBase *ISPBase, struct IOStdReq *io)
{
    struct ISPUnit *u = (struct ISPUnit *)io->io_Unit;
    struct ISPBuf *ib;

    ObtainSemaphore(&u->op_lock);
    cmd_streamoff(u, VIDEO_BUF_TYPE_OUTPUT);
    cmd_streamoff(u, VIDEO_BUF_TYPE_CAPTURE);
    cmd_streamoff(u, VIDEO_BUF_TYPE_META_CAPTURE);
    /* the firmware lets go of the table before it is freed */
    if (u->ls_handle)
        ls_param(u, NULL);
    if (u->enabled)
    {
        VCMMAL_PortDisable(&u->comp->control);
        VCMMAL_ComponentDisable(u->comp);
    }
    VCMMAL_ComponentDestroy(u->comp);
    if (u->ls_handle)
        ls_free(u);
    VCMMAL_Close(u->mmal);
    ReleaseSemaphore(&u->op_lock);
    while ((ib = (struct ISPBuf *)RemHead((struct List *)&u->lost)))
        FreeVec(ib);

    FreeVec(u);
    io->io_Unit = NULL;
    return TRUE;
}

ADD2INITLIB(GM_UNIQUENAME(Init), 0)
ADD2EXPUNGELIB(GM_UNIQUENAME(Expunge), 0)
ADD2OPENDEV(GM_UNIQUENAME(Open), 0)
ADD2CLOSEDEV(GM_UNIQUENAME(Close), 0)
