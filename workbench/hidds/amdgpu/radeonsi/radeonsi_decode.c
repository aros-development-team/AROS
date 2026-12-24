/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Desc: radeonsi.amdd's video decoder: gfx.hidd's decode interface on
          RadeonSI's gallium video codec.

          Everything gallium runs in one process of the library, the
          decode server: the screen (a DRM client of its own), its
          context, the codecs and the decode targets live there and not
          in the tasks that ask for them. Callers hand it one request at
          a time and wait for the answer.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <exec/memory.h>
#include <dos/dostags.h>
#include <hidd/gfx.h>
#include <amdd/amdd.h>

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "pipe/p_video_codec.h"
#include "pipe/p_video_enums.h"
#include "pipe/p_video_state.h"
#include "util/box.h"
#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/os_time.h"
#include "util/u_video.h"
#include "vl/vl_video_buffer.h"

#include <limits.h>
#include <string.h>

#include "amdd_gallium.h"
#include "radeonsi_decode.h"

#define DEC_SERVER_STACK    (8 * 1024 * 1024)
/* callers wait for every request: the server goes first on its CPU */
#define DEC_SERVER_PRIORITY  5

/* ---- the server ---- */

struct dec_request
{
    struct Message  msg;
    void            (*fn)(void *arg);
    void            *arg;
    BOOL            quit;
};

static struct SignalSemaphore dec_lock;     /* starting and stopping the server */
static struct MsgPort *dec_port;            /* the server's request port */
static struct Task *dec_parent;
static BOOL dec_failed;

/* server state */
static struct amdd_screen dec_scr = { .fd = -1 };
static struct pipe_context *dec_pipe;
static struct MinList dec_targets;

static void dec_server(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct dec_request *req;
    BOOL quit = FALSE;

    NEWLIST(&dec_targets);
    if (port)
    {
        if (amdd_screen_open(&dec_scr))
        {
            if (dec_scr.screen->get_video_param && dec_scr.screen->is_video_format_supported)
                dec_pipe = dec_scr.screen->context_create(dec_scr.screen, NULL, 0);
            if (!dec_pipe)
            {
                amdd_log("[RadeonSI] the card has no video decoder\n");
                amdd_screen_close(&dec_scr);
            }
        }
    }
    if (!dec_pipe)
    {
        if (port)
            DeleteMsgPort(port);
        Forbid();
        Signal(dec_parent, SIGF_SINGLE);
        return;
    }

    dec_port = port;
    Signal(dec_parent, SIGF_SINGLE);

    while (!quit)
    {
        WaitPort(port);
        while ((req = (struct dec_request *)GetMsg(port)))
        {
            if (req->quit && !IsListEmpty((struct List *)&dec_targets))
                ;
            else if (req->quit)
            {
                dec_pipe->destroy(dec_pipe);
                dec_pipe = NULL;
                amdd_screen_close(&dec_scr);
                quit = TRUE;
                Forbid();
                dec_port = NULL;
            }
            else
                req->fn(req->arg);
            ReplyMsg(&req->msg);
        }
    }
    DeleteMsgPort(port);
}

/* Start the server on first use; FALSE when the card cannot decode */
static BOOL dec_start(void)
{
    BOOL ok;

    ObtainSemaphore(&dec_lock);
    if (!dec_port && !dec_failed)
    {
        dec_parent = FindTask(NULL);
        SetSignal(0, SIGF_SINGLE);
        if (CreateNewProcTags(NP_Entry, (IPTR)dec_server, NP_Name, (IPTR)"RadeonSI decoder",
                NP_StackSize, DEC_SERVER_STACK, NP_Priority, DEC_SERVER_PRIORITY,
                NP_Input, 0, NP_Output, 0, NP_Error, 0, NP_CurrentDir, 0,
                NP_CopyVars, FALSE, TAG_DONE))
            Wait(SIGF_SINGLE);
        if (!dec_port)
            dec_failed = TRUE;
    }
    ok = dec_port != NULL;
    ReleaseSemaphore(&dec_lock);
    return ok;
}

/* Send the request to the server and wait for it. The reply port uses
   SIGB_SINGLE, so that no call fails for want of a signal */
static void dec_send(struct dec_request *req)
{
    struct MsgPort reply;

    memset(&reply, 0, sizeof(reply));
    reply.mp_Node.ln_Type = NT_MSGPORT;
    reply.mp_Flags = PA_SIGNAL;
    reply.mp_SigBit = SIGB_SINGLE;
    reply.mp_SigTask = FindTask(NULL);
    NEWLIST(&reply.mp_MsgList);

    req->msg.mn_Node.ln_Type = NT_MESSAGE;
    req->msg.mn_ReplyPort = &reply;
    req->msg.mn_Length = sizeof(*req);
    SetSignal(0, SIGF_SINGLE);
    PutMsg(dec_port, &req->msg);
    WaitPort(&reply);
    GetMsg(&reply);
}

/* Run fn(arg) in the server and wait for it; FALSE when there is no server */
static BOOL dec_call(void (*fn)(void *), void *arg)
{
    struct dec_request req;

    if (!dec_start())
        return FALSE;
    memset(&req, 0, sizeof(req));
    req.fn = fn;
    req.arg = arg;
    dec_send(&req);
    return TRUE;
}

/* ---- decode targets ---- */

static const struct
{
    LONG                    va;
    enum pipe_video_profile pipe;
}
dec_profiles[] =
{
    { VAProfileH264ConstrainedBaseline, PIPE_VIDEO_PROFILE_MPEG4_AVC_CONSTRAINED_BASELINE },
    { VAProfileH264Main,                PIPE_VIDEO_PROFILE_MPEG4_AVC_MAIN },
    { VAProfileH264High,                PIPE_VIDEO_PROFILE_MPEG4_AVC_HIGH },
    { VAProfileHEVCMain,                PIPE_VIDEO_PROFILE_HEVC_MAIN },
    { VAProfileHEVCMain10,              PIPE_VIDEO_PROFILE_HEVC_MAIN_10 },
    { VAProfileVP9Profile0,             PIPE_VIDEO_PROFILE_VP9_PROFILE0 },
    { VAProfileVP9Profile2,             PIPE_VIDEO_PROFILE_VP9_PROFILE2 },
};

static enum pipe_video_profile dec_profile(LONG va)
{
    unsigned i;

    for (i = 0; i < sizeof(dec_profiles) / sizeof(dec_profiles[0]); i++)
        if (dec_profiles[i].va == va)
            return dec_profiles[i].pipe;
    return PIPE_VIDEO_PROFILE_UNKNOWN;
}

static enum pipe_format dec_format(ULONG videofmt)
{
    switch (videofmt)
    {
    case vHidd_VideoFmt_NV12:   return PIPE_FORMAT_NV12;
    case vHidd_VideoFmt_P010:   return PIPE_FORMAT_P010;
    }
    return PIPE_FORMAT_NONE;
}

/* Whether t is a decode target: callers hand in what a bitmap gave them */
static BOOL dec_target_valid(const struct dec_target *t)
{
    struct dec_target *n;

    ForeachNode(&dec_targets, n)
    {
        if (n == t)
            return TRUE;
    }
    return FALSE;
}

/* Wait up to timeoutms for the target's decode */
static ULONG dec_target_settle(struct dec_target *t, ULONG timeoutms)
{
    if (t->fence)
    {
        struct pipe_video_codec *codec = t->dec ? t->dec->codec : NULL;
        uint64_t ns = (uint64_t)timeoutms * 1000000;

        if (codec)
        {
            if (!codec->fence_wait(codec, t->fence, ns))
                return vHidd_DecodeStatus_Busy;
            codec->destroy_fence(codec, t->fence);
        }
        t->fence = NULL;
    }
    return vHidd_DecodeStatus_Ready;
}

struct dec_target_args
{
    struct dec_target   *target;
    ULONG               videofmt, width, height;
    UBYTE               **addr;
    ULONG               *pitch;
    ULONG               *offsets;
    BOOL                written;
    BOOL                ok;
};

static void srv_target_alloc(void *p)
{
    struct dec_target_args *a = p;
    struct pipe_video_buffer templ;
    struct dec_target *t;
    ULONG bps = (a->videofmt == vHidd_VideoFmt_P010) ? 2 : 1;

    memset(&templ, 0, sizeof(templ));
    templ.buffer_format = dec_format(a->videofmt);
    templ.width = a->width;
    templ.height = a->height;
    if (templ.buffer_format == PIPE_FORMAT_NONE || !a->width || !a->height
        || a->width > DEC_MAX_DIMENSION || a->height > DEC_MAX_DIMENSION)
        return;

    t = AllocVec(sizeof(*t), MEMF_PUBLIC | MEMF_CLEAR);
    if (!t)
        return;
    t->videofmt = a->videofmt;
    t->width = a->width;
    t->height = a->height;
    t->pitch = ((a->width + 63) & ~63) * bps;
    t->uvoffset = t->pitch * a->height;
    t->shadowsize = t->uvoffset + t->pitch * ((a->height + 1) / 2);
    t->shadow = AllocVec(t->shadowsize, MEMF_PUBLIC | MEMF_CLEAR);
    if (t->shadow)
        t->vb = dec_pipe->create_video_buffer(dec_pipe, &templ);
    if (!t->vb)
    {
        FreeVec(t->shadow);
        FreeVec(t);
        return;
    }
    AddTail((struct List *)&dec_targets, (struct Node *)&t->node);
    a->target = t;
}

static void srv_target_free(void *p)
{
    struct dec_target_args *a = p;
    struct dec_target *t = a->target;

    if (!dec_target_valid(t))
        return;
    /* a decode that does not end is the card's: the buffer goes anyway */
    if (dec_target_settle(t, DEC_SETTLE_MS) != vHidd_DecodeStatus_Ready && t->dec && t->dec->codec)
    {
        t->dec->codec->destroy_fence(t->dec->codec, t->fence);
        t->fence = NULL;
    }
    if (t->dec && t->dec->cur == t)
        t->dec->cur = NULL;
    Remove((struct Node *)&t->node);
    t->vb->destroy(t->vb);
    FreeVec(t->shadow);
    FreeVec(t);
}

/* Copy the two planes between the buffer and the CPU's linear copy */
static BOOL dec_target_copy(struct dec_target *t, BOOL upload)
{
    struct pipe_resource *res[VL_NUM_COMPONENTS] = { NULL };
    ULONG plane;

    t->vb->get_resources(t->vb, res);
    for (plane = 0; plane < 2; plane++)
    {
        ULONG rows = plane ? (t->height + 1) / 2 : t->height;
        ULONG bytes = (t->width + (plane ? (t->width & 1) : 0)) * ((t->videofmt == vHidd_VideoFmt_P010) ? 2 : 1);
        UBYTE *cpu = t->shadow + (plane ? t->uvoffset : 0);
        struct pipe_transfer *transfer = NULL;
        struct pipe_box box;
        UBYTE *map;
        ULONG y;

        if (!res[plane])
            return FALSE;
        u_box_2d(0, 0, res[plane]->width0, rows, &box);
        if (upload)
        {
            dec_pipe->texture_subdata(dec_pipe, res[plane], 0, PIPE_MAP_WRITE, &box, cpu, t->pitch, 0);
            continue;
        }
        map = dec_pipe->texture_map(dec_pipe, res[plane], 0, PIPE_MAP_READ, &box, &transfer);
        if (!map)
            return FALSE;
        for (y = 0; y < rows; y++)
            CopyMem(map + (size_t)y * transfer->stride, cpu + (size_t)y * t->pitch, bytes);
        dec_pipe->texture_unmap(dec_pipe, transfer);
    }
    return TRUE;
}

static void srv_target_lock(void *p)
{
    struct dec_target_args *a = p;
    struct dec_target *t = a->target;

    if (!dec_target_valid(t) || dec_target_settle(t, DEC_SETTLE_MS) != vHidd_DecodeStatus_Ready
        || !dec_target_copy(t, FALSE))
        return;
    *a->addr = t->shadow;
    *a->pitch = t->pitch;
    a->offsets[0] = t->uvoffset;
    a->offsets[1] = 0;
    a->ok = TRUE;
}

static void srv_target_unlock(void *p)
{
    struct dec_target_args *a = p;

    if (a->written && dec_target_valid(a->target))
        dec_target_copy(a->target, TRUE);
}

APTR amdd_target_alloc(ULONG videofmt, ULONG width, ULONG height)
{
    struct dec_target_args a = { .videofmt = videofmt, .width = width, .height = height };

    dec_call(srv_target_alloc, &a);
    return a.target;
}

void amdd_target_free(APTR target)
{
    struct dec_target_args a = { .target = target };

    if (target)
        dec_call(srv_target_free, &a);
}

BOOL amdd_target_lock(APTR target, UBYTE **addr, ULONG *pitch, ULONG *offsets)
{
    struct dec_target_args a = { .target = target, .addr = addr, .pitch = pitch, .offsets = offsets };

    dec_call(srv_target_lock, &a);
    return a.ok;
}

void amdd_target_unlock(APTR target, BOOL written)
{
    struct dec_target_args a = { .target = target, .written = written };

    dec_call(srv_target_unlock, &a);
}

/* ---- capabilities ---- */

struct dec_query_args
{
    LONG                    profile;
    ULONG                   width, height;
    struct HIDD_DecodeCaps  *caps;
    BOOL                    ok;
};

static void srv_query(void *p)
{
    struct dec_query_args *a = p;
    const enum pipe_video_entrypoint ep = PIPE_VIDEO_ENTRYPOINT_BITSTREAM;
    enum pipe_video_profile profile = dec_profile(a->profile);
    struct pipe_screen *screen = dec_scr.screen;
    struct HIDD_DecodeCaps *caps = a->caps;

    if (profile == PIPE_VIDEO_PROFILE_UNKNOWN
        || !screen->get_video_param(screen, profile, ep, PIPE_VIDEO_CAP_SUPPORTED))
        return;

    caps->MaxWidth  = screen->get_video_param(screen, profile, ep, PIPE_VIDEO_CAP_MAX_WIDTH);
    caps->MaxHeight = screen->get_video_param(screen, profile, ep, PIPE_VIDEO_CAP_MAX_HEIGHT);
    caps->MinWidth  = screen->get_video_param(screen, profile, ep, PIPE_VIDEO_CAP_MIN_WIDTH);
    caps->MinHeight = screen->get_video_param(screen, profile, ep, PIPE_VIDEO_CAP_MIN_HEIGHT);
    if (screen->is_video_format_supported(screen, PIPE_FORMAT_NV12, profile, ep))
        caps->VideoFmtMask |= 1 << vHidd_VideoFmt_NV12;
    if (screen->is_video_format_supported(screen, PIPE_FORMAT_P010, profile, ep))
        caps->VideoFmtMask |= 1 << vHidd_VideoFmt_P010;
    caps->LayoutMask = 1 << vHidd_VideoLayout_Linear;

    a->ok = caps->VideoFmtMask != 0;
    if (a->ok && (a->width || a->height))
        a->ok = a->width >= caps->MinWidth && a->width <= caps->MaxWidth
             && a->height >= caps->MinHeight && a->height <= caps->MaxHeight;
    if (a->ok)
        caps->Flags = DCF_DECODE;
}

static BOOL dec_query(LONG profile, ULONG width, ULONG height, struct HIDD_DecodeCaps *caps)
{
    struct dec_query_args a = { .profile = profile, .width = width, .height = height, .caps = caps };

    memset(caps, 0, sizeof(*caps));
    if (dec_profile(profile) != PIPE_VIDEO_PROFILE_UNKNOWN)
        dec_call(srv_query, &a);
    if (!a.ok)
        memset(caps, 0, sizeof(*caps));
    return a.ok;
}

/* ---- sessions ---- */


void dec_codec_destroy(struct amdd_decode *dec)
{
    struct dec_target *t;

    if (!dec->codec)
        return;
    ForeachNode(&dec_targets, t)
    {
        if (t->dec == dec)
        {
            if (dec_target_settle(t, DEC_SETTLE_MS) != vHidd_DecodeStatus_Ready)
            {
                dec->codec->destroy_fence(dec->codec, t->fence);
                t->fence = NULL;
            }
            t->dec = NULL;
        }
    }
    dec->codec->destroy(dec->codec);
    dec->codec = NULL;
}

BOOL dec_codec_create(struct amdd_decode *dec)
{
    struct pipe_video_codec templ;

    memset(&templ, 0, sizeof(templ));
    templ.profile = dec->profile;
    templ.entrypoint = PIPE_VIDEO_ENTRYPOINT_BITSTREAM;
    templ.width = dec->width;
    templ.height = dec->height;
    templ.max_references = dec->max_references;
    if (u_reduce_video_profile(dec->profile) == PIPE_VIDEO_FORMAT_MPEG4_AVC)
        templ.level = u_get_h264_level(templ.width, templ.height, &templ.max_references);
    dec->codec = dec_pipe->create_video_codec(dec_pipe, &templ);
    return dec->codec != NULL;
}

static void srv_open(void *p)
{
    struct dec_session_args *a = p;
    struct amdd_decode *dec = a->dec;

    dec->profile = dec_profile(a->profile);
    dec->width = a->width;
    dec->height = a->height;
    dec->h264_pps.sps = &dec->h264_sps;
    if (u_reduce_video_profile(dec->profile) == PIPE_VIDEO_FORMAT_HEVC)
    {
        dec->h265_pps.sps = &dec->h265_sps;
        dec->desc.h265.pps = &dec->h265_pps;
        dec->max_references = PIPE_H265_MAX_REFERENCES;
    }
    else if (u_reduce_video_profile(dec->profile) == PIPE_VIDEO_FORMAT_VP9)
        dec->max_references = 8;
    else
        dec->desc.h264.pps = &dec->h264_pps;
    a->ok = dec->profile != PIPE_VIDEO_PROFILE_UNKNOWN;
}

static void srv_close(void *p)
{
    struct dec_session_args *a = p;
    struct amdd_decode *dec = a->dec;
    struct dec_target *t;

    dec_codec_destroy(dec);
    ForeachNode(&dec_targets, t)
    {
        if (t->dec == dec)
            t->dec = NULL;
    }
}

static void srv_begin(void *p)
{
    struct dec_session_args *a = p;
    struct amdd_decode *dec = a->dec;
    struct dec_target *t = a->target;

    if (!dec_target_valid(t) || t->width < dec->width || t->height < dec->height
        || dec_target_settle(t, DEC_SETTLE_MS) != vHidd_DecodeStatus_Ready)
        return;
    dec->cur = t;
    dec->begun = FALSE;
    dec->failed = FALSE;
    dec->have_picture = FALSE;
    dec->nslices = 0;
    a->ok = TRUE;
}

/* Whether a 00 00 01 start code is in the first bytes of the slice data */
static BOOL dec_has_startcode(const UBYTE *data, ULONG size)
{
    ULONG i, n = (size < 64) ? size : 64;

    for (i = 0; i + 2 < n; i++)
        if (!data[i] && !data[i + 1] && data[i + 2] == 1)
            return TRUE;
    return FALSE;
}

/* ---- frames ---- */

static void srv_params(void *p)
{
    struct dec_session_args *a = p;
    struct amdd_decode *dec = a->dec;

    /* the references are this frame's picture's: none is kept from the last */
    if (dec->cur && !dec->failed && (a->type == VAPictureParameterBufferType || dec->have_picture))
    {
        switch (u_reduce_video_profile(dec->profile))
        {
        case PIPE_VIDEO_FORMAT_MPEG4_AVC:   a->ok = dec_h264_params(dec, a);    break;
        case PIPE_VIDEO_FORMAT_HEVC:        a->ok = dec_hevc_params(dec, a);    break;
        case PIPE_VIDEO_FORMAT_VP9:         a->ok = dec_vp9_params(dec, a);     break;
        default:                            break;
        }
    }
    if (!a->ok)
        dec->failed = TRUE;
    else if (a->type == VAPictureParameterBufferType)
        dec->have_picture = TRUE;
}

static void srv_bitstream(void *p)
{
    static const UBYTE startcode[] = { 0x00, 0x00, 0x01 };
    struct dec_session_args *a = p;
    struct amdd_decode *dec = a->dec;
    const void *bufs[2];
    unsigned sizes[2];
    unsigned n = 0;

    if (!dec->cur || dec->failed || !dec->have_picture || !dec->codec || !a->size)
    {
        dec->failed = TRUE;
        return;
    }
    switch (u_reduce_video_profile(dec->profile))
    {
    case PIPE_VIDEO_FORMAT_MPEG4_AVC:
    case PIPE_VIDEO_FORMAT_HEVC:
        if (!dec_has_startcode(a->data, a->size))
        {
            bufs[n] = startcode;
            sizes[n++] = sizeof(startcode);
            if (u_reduce_video_profile(dec->profile) == PIPE_VIDEO_FORMAT_HEVC)
                dec_hevc_slice_header(dec, a->data, a->size);
        }
        break;
    case PIPE_VIDEO_FORMAT_VP9:
        dec_vp9_frame_header(dec, a->data, a->size);
        break;
    default:
        break;
    }
    bufs[n] = a->data;
    sizes[n++] = a->size;

    dec->desc.base.profile = dec->profile;
    dec->desc.base.entry_point = PIPE_VIDEO_ENTRYPOINT_BITSTREAM;
    if (!dec->begun)
    {
        dec->codec->begin_frame(dec->codec, dec->cur->vb, &dec->desc.base);
        dec->begun = TRUE;
    }
    dec->codec->decode_bitstream(dec->codec, dec->cur->vb, &dec->desc.base, n, bufs, sizes);
    a->ok = TRUE;
}

static void srv_end(void *p)
{
    struct dec_session_args *a = p;
    struct amdd_decode *dec = a->dec;
    struct dec_target *t = dec->cur;

    dec->cur = NULL;
    if (!t || dec->failed || !dec->begun || !dec->nslices)
        return;
    t->dec = dec;
    dec->desc.base.flush_flags = 0;
    dec->desc.base.out_fence = &t->fence;
    if (dec->codec->end_frame(dec->codec, t->vb, &dec->desc.base) != 0)
    {
        amdd_log("[RadeonSI] decode: the frame was not accepted\n");
        return;
    }
    a->ok = TRUE;
}

static void srv_sync(void *p)
{
    struct dec_session_args *a = p;

    if (dec_target_valid(a->target))
        a->result = dec_target_settle(a->target, MIN2(a->timeoutms, DEC_SYNC_MAX_MS));
}

/* The decode target of (bitmap, buffer), from the driver */
static struct dec_target *dec_target_of(OOP_Object *bitmap, ULONG buffer)
{
    if (amdd_host.size < offsetof(struct amdd_host, decode_target) + sizeof(amdd_host.decode_target)
        || !amdd_host.decode_target || !bitmap)
        return NULL;
    return amdd_host.decode_target(bitmap, buffer);
}

/* The whole frame, in the server */
static void srv_frame(void *p)
{
    struct dec_session_args *f = p;
    struct amdd_decode *dec = f->dec;
    struct dec_session_args a = { .dec = dec, .target = dec->q_target };
    ULONG i;

    srv_begin(&a);
    if (!a.ok)
        return;
    for (i = 0; i < dec->q_nsteps; i++)
    {
        const struct dec_step *step = &dec->q_steps[i];
        struct dec_session_args s = { .dec = dec, .type = step->type, .data = dec->q_data + step->offset,
            .size = step->size, .count = step->count };

        if (step->type == ~(ULONG)0)
        {
            s.size = step->count;
            srv_bitstream(&s);
        }
        else
        {
            unsigned r;

            for (r = 0; r < DEC_MAX_SURFACES; r++)
                s.refs[r] = dec_target_valid(step->refs[r]) ? step->refs[r] : NULL;
            srv_params(&s);
        }
        if (!s.ok)
        {
            dec->cur = NULL;
            return;
        }
    }
    srv_end(f);
}

/* Room for `size` more bytes of the frame; NULL when there is none */
static UBYTE *dec_queue_data(struct amdd_decode *dec, ULONG size)
{
    UBYTE *at;

    if (dec->q_used > DEC_MAX_FRAME_DATA || size > DEC_MAX_FRAME_DATA - dec->q_used)
        return NULL;
    if (dec->q_used + size > dec->q_size)
    {
        ULONG grown = (dec->q_used + size + 0xffff) & ~0xffffUL;
        UBYTE *data = AllocVec(grown, MEMF_PUBLIC);

        if (!data)
            return NULL;
        if (dec->q_data)
        {
            CopyMem(dec->q_data, data, dec->q_used);
            FreeVec(dec->q_data);
        }
        dec->q_data = data;
        dec->q_size = grown;
    }
    at = dec->q_data + dec->q_used;
    dec->q_used += (size + 15) & ~15UL;
    return at;
}

static struct dec_step *dec_queue_step(struct amdd_decode *dec, ULONG type, APTR data, ULONG size, ULONG count)
{
    struct dec_step *step;
    UBYTE *copy;

    if (!dec->q_target || dec->q_failed || !data || dec->q_nsteps >= DEC_MAX_STEPS
        || !size || !count || size > DEC_MAX_FRAME_DATA / count
        || !(copy = dec_queue_data(dec, size * count)))
    {
        dec->q_failed = TRUE;
        return NULL;
    }
    CopyMem(data, copy, size * count);
    step = &dec->q_steps[dec->q_nsteps++];
    memset(step, 0, sizeof(*step));
    step->type = type;
    step->offset = copy - dec->q_data;
    step->size = size;
    step->count = count;
    return step;
}

static BOOL di_begin(APTR obj, OOP_Object *bitmap, ULONG buffer)
{
    struct amdd_decode *dec = obj;

    dec->q_target = dec_target_of(bitmap, buffer);
    dec->q_nsteps = 0;
    dec->q_used = 0;
    dec->q_failed = FALSE;
    return dec->q_target != NULL;
}

static BOOL di_params(APTR obj, ULONG type, APTR data, ULONG size, ULONG count)
{
    struct amdd_decode *dec = obj;
    struct dec_step *step;

    /* only what the codecs take: a refused buffer must fail here, not when
       the frame ends */
    if (type != VAPictureParameterBufferType && type != VAIQMatrixBufferType
        && type != VASliceParameterBufferType)
        return FALSE;
    step = dec_queue_step(dec, type, data, size, count);
    if (!step)
        return FALSE;
    /* The surfaces the picture names are the caller's: resolve them here,
       in its task */
    if (type == VAPictureParameterBufferType)
    {
        ULONG ids[DEC_MAX_SURFACES];
        unsigned i;

        for (i = 0; i < DEC_MAX_SURFACES; i++)
            ids[i] = VA_INVALID_SURFACE;
        switch (u_reduce_video_profile(dec->profile))
        {
        case PIPE_VIDEO_FORMAT_MPEG4_AVC:   dec_h264_surfaces(data, size, ids); break;
        case PIPE_VIDEO_FORMAT_HEVC:        dec_hevc_surfaces(data, size, ids); break;
        case PIPE_VIDEO_FORMAT_VP9:         dec_vp9_surfaces(data, size, ids);  break;
        default:                            break;
        }
        for (i = 0; i < DEC_MAX_SURFACES; i++)
        {
            struct HIDD_DecodeSurfaceMsg msg = { .SurfaceID = ids[i] };

            if (ids[i] != VA_INVALID_SURFACE && CallHookPkt(dec->resolve, dec->iface, &msg))
                step->refs[i] = dec_target_of(msg.BitMap, msg.Buffer);
        }
    }
    return TRUE;
}

static BOOL di_bitstream(APTR obj, APTR data, ULONG size)
{
    return dec_queue_step(obj, ~(ULONG)0, data, 1, size) != NULL;
}

static BOOL di_end(APTR obj)
{
    struct amdd_decode *dec = obj;
    struct dec_session_args a = { .dec = dec };

    if (dec->q_target && !dec->q_failed && dec->q_nsteps)
        dec_call(srv_frame, &a);
    dec->q_target = NULL;
    return a.ok;
}

static ULONG di_sync(APTR obj, OOP_Object *bitmap, ULONG buffer, ULONG timeoutms)
{
    struct dec_session_args a = { .dec = obj, .target = dec_target_of(bitmap, buffer) };

    if (!a.target)
        return vHidd_DecodeStatus_Error;
    /* in slices: the server serves the other callers between them */
    for (;;)
    {
        a.timeoutms = MIN2(timeoutms, DEC_SYNC_MAX_MS);
        a.result = vHidd_DecodeStatus_Error;
        dec_call(srv_sync, &a);
        if (a.result != vHidd_DecodeStatus_Busy)
            break;
        if (timeoutms != ~(ULONG)0)
            timeoutms -= a.timeoutms;
        if (!timeoutms)
            break;
    }
    return a.result;
}

static ULONG di_status(APTR obj, OOP_Object *bitmap, ULONG buffer)
{
    return di_sync(obj, bitmap, buffer, 0);
}

static const struct HIDD_DecodeInterface dec_vectors =
{
    sizeof(struct HIDD_DecodeInterface),
    di_begin,
    di_params,
    di_bitstream,
    di_end,
    di_sync,
    di_status
};

/* ---- library interface (include/amdd/amdd.h) ---- */

const struct HIDD_DecodeInterface *amdd_decoder(LONG profile, ULONG width, ULONG height,
    struct HIDD_DecodeCaps *caps, ULONG *datasize)
{
    struct HIDD_DecodeCaps tmp;

    if (!dec_query(profile, width, height, caps ? caps : &tmp))
        return NULL;
    if (datasize)
        *datasize = sizeof(struct amdd_decode);
    return &dec_vectors;
}

BOOL amdd_decoder_open(APTR data, APTR iface, LONG profile, ULONG width, ULONG height,
    struct Hook *resolve)
{
    struct amdd_decode *dec = data;
    struct dec_session_args a = { .dec = dec, .profile = profile, .width = width, .height = height };

    if (!resolve)
        return FALSE;
    dec->iface = iface;
    dec->resolve = resolve;
    dec->q_steps = AllocVec(sizeof(struct dec_step) * DEC_MAX_STEPS, MEMF_PUBLIC);
    if (!dec->q_steps)
        return FALSE;
    dec_call(srv_open, &a);
    if (!a.ok)
    {
        FreeVec(dec->q_steps);
        dec->q_steps = NULL;
    }
    return a.ok;
}

void amdd_decoder_close(APTR data)
{
    struct dec_session_args a = { .dec = data };

    /* without a server there is nothing of the session in one */
    dec_call(srv_close, &a);
    FreeVec(((struct amdd_decode *)data)->q_steps);
    FreeVec(((struct amdd_decode *)data)->q_data);
}

void amdd_decode_init(void)
{
    InitSemaphore(&dec_lock);
}

/* Stop the server, unless decode targets are left: they are its buffers */
void amdd_decode_exit(void)
{
    ObtainSemaphore(&dec_lock);
    if (dec_port)
    {
        struct dec_request req;

        memset(&req, 0, sizeof(req));
        req.quit = TRUE;
        dec_send(&req);
    }
    dec_failed = FALSE;
    ReleaseSemaphore(&dec_lock);
}
