#ifndef RADEONSI_DECODE_H
#define RADEONSI_DECODE_H
/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    radeonsi.amdd's video decoder: the session, and the codecs' translation
    of VA parameter buffers into gallium picture descriptions.
*/

#include <exec/types.h>
#include <exec/nodes.h>
#include <utility/hooks.h>

#include "pipe/p_video_codec.h"
#include "pipe/p_video_enums.h"
#include "pipe/p_video_state.h"

#include "amdd_vadec.h"

#define DEC_MAX_SLICES      128
#define DEC_MAX_SURFACES    16
#define DEC_MAX_STEPS       192
/* the parameter and bitstream bytes of one frame */
#define DEC_MAX_FRAME_DATA  (64UL * 1024 * 1024)
/* no decoder takes larger pictures; keeps the buffer sizes in 32 bits */
#define DEC_MAX_DIMENSION   16384
/* how long a decode into a target is waited for before the target is used
   again, read or freed */
#define DEC_SETTLE_MS       2000
/* the longest a caller's Sync waits in the server: others queue behind it */
#define DEC_SYNC_MAX_MS     2000

struct dec_target;

/* One SubmitParams or SubmitBitstream of a frame */
struct dec_step
{
    ULONG               type;       /* VABufferType; ~0 for bitstream */
    ULONG               offset;     /* of its data in q_data */
    ULONG               size, count;
    struct dec_target   *refs[DEC_MAX_SURFACES];
};

#ifndef VA_SLICE_DATA_FLAG_ALL
#define VA_SLICE_DATA_FLAG_ALL          0x00
#define VA_SLICE_DATA_FLAG_BEGIN        0x01
#define VA_SLICE_DATA_FLAG_MIDDLE       0x02
#define VA_SLICE_DATA_FLAG_END          0x04
#endif

struct amdd_decode;

struct dec_target
{
    struct MinNode              node;
    struct pipe_video_buffer    *vb;
    ULONG                       videofmt;
    ULONG                       width, height;
    struct amdd_decode          *dec;       /* the session of its last decode */
    struct pipe_fence_handle    *fence;     /* that decode, while not known finished */
    UBYTE                       *shadow;    /* the CPU's linear copy */
    ULONG                       pitch;      /* bytes per row of both planes */
    ULONG                       uvoffset;
    ULONG                       shadowsize;
};

struct amdd_decode
{
    APTR                            iface;
    struct Hook                     *resolve;
    enum pipe_video_profile         profile;
    ULONG                           width, height;

    struct pipe_video_codec         *codec;
    ULONG                           max_references;
    /* The frame being collected in the caller's task: its parameter and
       bitstream buffers are copied here and handed to the decode server
       in one request when the frame ends. */
    struct dec_target               *q_target;
    struct dec_step                 *q_steps;
    ULONG                           q_nsteps;
    UBYTE                           *q_data;
    ULONG                           q_used, q_size;
    BOOL                            q_failed;

    struct dec_target               *cur;
    BOOL                            begun;      /* begin_frame was called for cur */
    BOOL                            failed;     /* the frame cannot be decoded */
    BOOL                            have_picture;   /* the frame's picture parameters were taken */
    ULONG                           nslices;

    union
    {
        struct pipe_picture_desc        base;
        struct pipe_h264_picture_desc   h264;
        struct pipe_h265_picture_desc   h265;
        struct pipe_vp9_picture_desc    vp9;
    } desc;
    struct pipe_h264_sps            h264_sps;
    struct pipe_h264_pps            h264_pps;
    struct pipe_h265_sps            h265_sps;
    struct pipe_h265_pps            h265_pps;
};

/* A request of a session to the decode server */
struct dec_session_args
{
    struct amdd_decode  *dec;
    LONG                profile;
    ULONG               width, height;
    struct dec_target   *target;
    struct dec_target   *refs[DEC_MAX_SURFACES];      /* the picture's reference surfaces, resolved by the caller */
    ULONG               type;
    APTR                data;
    ULONG               size, count;
    ULONG               timeoutms;
    ULONG               result;
    BOOL                ok;
};

/* radeonsi_decode.c */
BOOL dec_codec_create(struct amdd_decode *dec);
void dec_codec_destroy(struct amdd_decode *dec);

/*
 * Per codec: params() takes one VA parameter buffer (a->type, data, size,
 * count; a->refs holds the targets of the surfaces surfaces() named, in
 * its order). surfaces() lists the surface IDs a picture parameter buffer
 * refers to, VA_INVALID_SURFACE for none.
 */
BOOL dec_h264_params(struct amdd_decode *dec, struct dec_session_args *a);
void dec_h264_surfaces(APTR data, ULONG size, ULONG *ids);
BOOL dec_hevc_params(struct amdd_decode *dec, struct dec_session_args *a);
void dec_hevc_surfaces(APTR data, ULONG size, ULONG *ids);
void dec_hevc_slice_header(struct amdd_decode *dec, const void *data, unsigned size);
BOOL dec_vp9_params(struct amdd_decode *dec, struct dec_session_args *a);
void dec_vp9_surfaces(APTR data, ULONG size, ULONG *ids);
void dec_vp9_frame_header(struct amdd_decode *dec, const void *data, unsigned size);

static inline struct pipe_video_buffer *dec_target_buffer(struct dec_target *t)
{
    return t ? t->vb : NULL;
}

#endif /* RADEONSI_DECODE_H */
