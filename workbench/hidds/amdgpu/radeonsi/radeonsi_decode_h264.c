/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Desc: radeonsi.amdd's video decoder, H.264: VA parameter buffers into
          the gallium picture description. The translation is that of
          Mesa's VA frontend (src/gallium/frontends/va/picture_h264.c):

    Copyright 2010 Thomas Balling Sørensen & Orasanu Lucian.
    Copyright 2014 Advanced Micro Devices, Inc.
    All Rights Reserved.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the
    "Software"), to deal in the Software without restriction, including
    without limitation the rights to use, copy, modify, merge, publish,
    distribute, sub license, and/or sell copies of the Software, and to
    permit persons to whom the Software is furnished to do so, subject to
    the following conditions:

    The above copyright notice and this permission notice (including the
    next paragraph) shall be included in all copies or substantial portions
    of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
    OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
    MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
    IN NO EVENT SHALL THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR
    ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
    TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
    SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#include "util/u_math.h"

#include <limits.h>
#include <string.h>

#include "radeonsi_decode.h"


#ifndef VA_PICTURE_H264_NON_EXISTING
#define VA_PICTURE_H264_NON_EXISTING    0x00000020
#endif

static void h264_ref_reset(struct pipe_h264_picture_desc *h264, unsigned i)
{
    h264->ref[i] = NULL;
    h264->frame_num_list[i] = 0;
    h264->is_long_term[i] = 0;
    h264->top_is_reference[i] = 0;
    h264->bottom_is_reference[i] = 0;
    h264->is_non_existing[i] = 0;
    h264->field_order_cnt_list[i][0] = 0;
    h264->field_order_cnt_list[i][1] = 0;
}

static BOOL h264_picture(struct amdd_decode *dec, struct dec_session_args *a)
{
    VAPictureParameterBufferH264 *va = a->data;
    struct pipe_h264_picture_desc *h264 = &dec->desc.h264;
    struct pipe_h264_pps *pps = &dec->h264_pps;
    struct pipe_h264_sps *sps = &dec->h264_sps;
    ULONG maxrefs;
    unsigned i;

    if (a->size < sizeof(*va) || a->count != 1)
        return FALSE;

    h264->slice_count = 0;
    h264->field_order_cnt[0] = va->CurrPic.TopFieldOrderCnt;
    h264->field_order_cnt[1] = va->CurrPic.BottomFieldOrderCnt;
    sps->pic_width_in_mbs_minus1 = va->picture_width_in_mbs_minus1;
    sps->pic_height_in_mbs_minus1 = va->picture_height_in_mbs_minus1;
    sps->bit_depth_luma_minus8 = va->bit_depth_luma_minus8;
    sps->bit_depth_chroma_minus8 = va->bit_depth_chroma_minus8;
    h264->num_ref_frames = va->num_ref_frames;
    sps->chroma_format_idc = va->seq_fields.bits.chroma_format_idc;
    sps->gaps_in_frame_num_value_allowed_flag = va->seq_fields.bits.gaps_in_frame_num_value_allowed_flag;
    sps->frame_mbs_only_flag = va->seq_fields.bits.frame_mbs_only_flag;
    sps->mb_adaptive_frame_field_flag = va->seq_fields.bits.mb_adaptive_frame_field_flag;
    sps->direct_8x8_inference_flag = va->seq_fields.bits.direct_8x8_inference_flag;
    sps->MinLumaBiPredSize8x8 = va->seq_fields.bits.MinLumaBiPredSize8x8;
    sps->log2_max_frame_num_minus4 = va->seq_fields.bits.log2_max_frame_num_minus4;
    sps->pic_order_cnt_type = va->seq_fields.bits.pic_order_cnt_type;
    sps->log2_max_pic_order_cnt_lsb_minus4 = va->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4;
    sps->delta_pic_order_always_zero_flag = va->seq_fields.bits.delta_pic_order_always_zero_flag;
    pps->pic_init_qp_minus26 = va->pic_init_qp_minus26;
    pps->pic_init_qs_minus26 = va->pic_init_qs_minus26;
    pps->chroma_qp_index_offset = va->chroma_qp_index_offset;
    pps->second_chroma_qp_index_offset = va->second_chroma_qp_index_offset;
    pps->entropy_coding_mode_flag = va->pic_fields.bits.entropy_coding_mode_flag;
    pps->weighted_pred_flag = va->pic_fields.bits.weighted_pred_flag;
    pps->weighted_bipred_idc = va->pic_fields.bits.weighted_bipred_idc;
    pps->transform_8x8_mode_flag = va->pic_fields.bits.transform_8x8_mode_flag;
    h264->field_pic_flag = va->pic_fields.bits.field_pic_flag;
    pps->constrained_intra_pred_flag = va->pic_fields.bits.constrained_intra_pred_flag;
    pps->bottom_field_pic_order_in_frame_present_flag = va->pic_fields.bits.pic_order_present_flag;
    pps->deblocking_filter_control_present_flag = va->pic_fields.bits.deblocking_filter_control_present_flag;
    pps->redundant_pic_cnt_present_flag = va->pic_fields.bits.redundant_pic_cnt_present_flag;
    h264->frame_num = va->frame_num;
    h264->is_reference = va->pic_fields.bits.reference_pic_flag;
    h264->bottom_field_flag = va->pic_fields.bits.field_pic_flag
        && (va->CurrPic.flags & VA_PICTURE_H264_BOTTOM_FIELD) != 0;

    /* the codec is made for the stream's number of reference frames */
    maxrefs = h264->num_ref_frames ? MIN2(h264->num_ref_frames, 16) : dec->max_references;
    if (dec->codec && maxrefs != dec->max_references)
        dec_codec_destroy(dec);
    dec->max_references = maxrefs;

    for (i = 0; i < dec->max_references; i++)
    {
        const VAPictureH264 *ref = &va->ReferenceFrames[i];
        unsigned field = ref->flags & (VA_PICTURE_H264_TOP_FIELD | VA_PICTURE_H264_BOTTOM_FIELD);

        if ((ref->flags & VA_PICTURE_H264_INVALID) || ref->picture_id == VA_INVALID_SURFACE)
            break;
        h264->ref[i] = dec_target_buffer(a->refs[i]);
        h264->frame_num_list[i] = ref->frame_idx;
        h264->is_long_term[i] = !!(ref->flags & VA_PICTURE_H264_LONG_TERM_REFERENCE);
        h264->top_is_reference[i] = !field || !!(ref->flags & VA_PICTURE_H264_TOP_FIELD);
        h264->bottom_is_reference[i] = !field || !!(ref->flags & VA_PICTURE_H264_BOTTOM_FIELD);
        h264->is_non_existing[i] = !!(ref->flags & VA_PICTURE_H264_NON_EXISTING);
        h264->field_order_cnt_list[i][0] =
            field != VA_PICTURE_H264_BOTTOM_FIELD ? ref->TopFieldOrderCnt : INT_MAX;
        h264->field_order_cnt_list[i][1] =
            field != VA_PICTURE_H264_TOP_FIELD ? ref->BottomFieldOrderCnt : INT_MAX;
    }
    for (; i < 16; i++)
        h264_ref_reset(h264, i);

    h264->slice_parameter.slice_info_present = false;
    memset(h264->slice_parameter.slice_data_flag, 0, sizeof(h264->slice_parameter.slice_data_flag));
    memset(h264->slice_parameter.slice_data_offset, 0, sizeof(h264->slice_parameter.slice_data_offset));
    memset(h264->slice_parameter.slice_data_size, 0, sizeof(h264->slice_parameter.slice_data_size));

    return dec->codec || dec_codec_create(dec);
}

static BOOL h264_iqmatrix(struct amdd_decode *dec, struct dec_session_args *a)
{
    VAIQMatrixBufferH264 *va = a->data;

    if (a->size < sizeof(*va) || a->count != 1)
        return FALSE;
    memcpy(dec->h264_pps.ScalingList4x4, va->ScalingList4x4, 6 * 16);
    memcpy(dec->h264_pps.ScalingList8x8, va->ScalingList8x8, 2 * 64);
    return TRUE;
}

static BOOL h264_slices(struct amdd_decode *dec, struct dec_session_args *a)
{
    struct pipe_h264_picture_desc *h264 = &dec->desc.h264;
    ULONG i;

    if (a->size < sizeof(VASliceParameterBufferH264) || !a->count)
        return FALSE;
    for (i = 0; i < a->count; i++)
    {
        VASliceParameterBufferH264 *va = (APTR)((UBYTE *)a->data + (size_t)i * a->size);
        ULONG n = h264->slice_count + i;

        if (!i)
        {
            h264->num_ref_idx_l0_active_minus1 = va->num_ref_idx_l0_active_minus1;
            h264->num_ref_idx_l1_active_minus1 = va->num_ref_idx_l1_active_minus1;
        }
        if (n >= DEC_MAX_SLICES)
            return FALSE;
        h264->slice_parameter.slice_info_present = true;
        h264->slice_parameter.slice_type[n] = va->slice_type;
        h264->slice_parameter.slice_data_size[n] = va->slice_data_size;
        h264->slice_parameter.slice_data_offset[n] = va->slice_data_offset;
        switch (va->slice_data_flag)
        {
        case VA_SLICE_DATA_FLAG_ALL:
            h264->slice_parameter.slice_data_flag[n] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_WHOLE;
            break;
        case VA_SLICE_DATA_FLAG_BEGIN:
            h264->slice_parameter.slice_data_flag[n] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_BEGIN;
            break;
        case VA_SLICE_DATA_FLAG_MIDDLE:
            h264->slice_parameter.slice_data_flag[n] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_MIDDLE;
            break;
        case VA_SLICE_DATA_FLAG_END:
            h264->slice_parameter.slice_data_flag[n] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_END;
            break;
        }
    }
    h264->slice_count += a->count;
    dec->nslices += a->count;
    return TRUE;
}

BOOL dec_h264_params(struct amdd_decode *dec, struct dec_session_args *a)
{
    switch (a->type)
    {
    case VAPictureParameterBufferType:  return h264_picture(dec, a);
    case VAIQMatrixBufferType:          return h264_iqmatrix(dec, a);
    case VASliceParameterBufferType:    return h264_slices(dec, a);
    }
    return FALSE;
}

void dec_h264_surfaces(APTR data, ULONG size, ULONG *ids)
{
    VAPictureParameterBufferH264 *va = data;
    unsigned i;

    if (size < sizeof(*va))
        return;
    for (i = 0; i < 16; i++)
    {
        if ((va->ReferenceFrames[i].flags & VA_PICTURE_H264_INVALID)
            || va->ReferenceFrames[i].picture_id == VA_INVALID_SURFACE)
            break;
        ids[i] = va->ReferenceFrames[i].picture_id;
    }
}
